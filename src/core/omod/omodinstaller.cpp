/*!
 * \file omodinstaller.cpp
 * \brief Implementation of the OmodInstaller class.
 */

#include "omodinstaller.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <lzma.h>
#include <sstream>
#include <stdexcept>

namespace sfs = std::filesystem;
namespace omod
{

// ---------------------------------------------------------------------------
// Static helpers
// ---------------------------------------------------------------------------

std::string OmodInstaller::readNetString(const uint8_t*& ptr, const uint8_t* end)
{
  // .NET BinaryWriter string: 7-bit variable-length integer length + UTF-8 bytes
  int32_t length = 0;
  int shift = 0;
  while(ptr < end)
  {
    uint8_t b = *ptr++;
    length |= (int32_t)(b & 0x7F) << shift;
    if(!(b & 0x80))
      break;
    shift += 7;
    if(shift > 28)
      throw std::runtime_error("OMOD: malformed string length");
  }
  if(length < 0 || ptr + length > end)
    throw std::runtime_error("OMOD: string out of bounds");
  std::string result(reinterpret_cast<const char*>(ptr), length);
  ptr += length;
  return result;
}

int32_t OmodInstaller::readInt32LE(const uint8_t*& ptr)
{
  int32_t v = 0;
  for(int i = 0; i < 4; ++i)
    v |= (int32_t)(*ptr++) << (i * 8);
  return v;
}

uint64_t OmodInstaller::readUInt64LE(const uint8_t*& ptr)
{
  uint64_t v = 0;
  for(int i = 0; i < 8; ++i)
    v |= (uint64_t)(*ptr++) << (i * 8);
  return v;
}

OmodConfig OmodInstaller::readConfigBinary(const std::vector<uint8_t>& data)
{
  const uint8_t* ptr = data.data();
  const uint8_t* end = ptr + data.size();

  if(ptr >= end)
    throw std::runtime_error("OMOD: empty config");

  uint8_t format_version = *ptr++;

  OmodConfig cfg;
  if(format_version < 2)
    throw std::runtime_error("OMOD: unsupported config version");

  cfg.name = readNetString(ptr, end);
  cfg.version_major = readInt32LE(ptr);
  cfg.version_minor = readInt32LE(ptr);
  cfg.author = readNetString(ptr, end);
  cfg.email = readNetString(ptr, end);
  cfg.website = readNetString(ptr, end);
  cfg.description = readNetString(ptr, end);
  return cfg;
}

std::vector<CrcEntry> OmodInstaller::readCrcBinary(const std::vector<uint8_t>& data)
{
  std::vector<CrcEntry> entries;
  const uint8_t* ptr = data.data();
  const uint8_t* end = ptr + data.size();

  while(ptr < end)
  {
    if(ptr + 1 > end)
      break;
    uint8_t name_len = *ptr++;
    if(ptr + name_len + 12 > end)
      break;
    std::string raw_name(reinterpret_cast<const char*>(ptr), name_len);
    ptr += name_len;

    // CRC32 (4 bytes LE)
    uint32_t crc = 0;
    for(int i = 0; i < 4; ++i)
      crc |= (uint32_t)(*ptr++) << (i * 8);

    // File size (8 bytes LE)
    uint64_t size = 0;
    for(int i = 0; i < 8; ++i)
      size |= (uint64_t)(*ptr++) << (i * 8);

    // Convert Windows backslashes to forward slashes
    std::replace(raw_name.begin(), raw_name.end(), '\\', '/');
    entries.push_back({ sfs::path(raw_name), crc, size });
  }
  return entries;
}

void OmodInstaller::decompressLzma(const sfs::path& src,
                                    const std::vector<CrcEntry>& entries,
                                    const sfs::path& dest_dir)
{
  std::ifstream in(src, std::ios::binary);
  if(!in)
    throw std::runtime_error("OMOD: cannot open data file for decompression");

  // OBMM format: [5 bytes LZMA properties][raw LZMA stream]
  // lzma_alone_decoder expects [5 props][8-byte uncompressed size LE][stream].
  // We read the 5 props and inject the exact total uncompressed size (sum of entry
  // sizes from data.crc) so the decoder knows when to stop without relying on an EOPM.
  uint64_t total_size = 0;
  for(const auto& e : entries)
    total_size += e.size;

  uint8_t alone_header[13];
  in.read(reinterpret_cast<char*>(alone_header), 5);
  if(in.gcount() != 5)
    throw std::runtime_error("OMOD: truncated LZMA properties");
  for(int i = 0; i < 8; ++i)
    alone_header[5 + i] = static_cast<uint8_t>((total_size >> (i * 8)) & 0xFF);

  lzma_stream stream = LZMA_STREAM_INIT;
  lzma_ret ret = lzma_alone_decoder(&stream, UINT64_MAX);
  if(ret != LZMA_OK)
    throw std::runtime_error("OMOD: failed to initialize LZMA decoder");

  constexpr size_t BUF_IN = 65536;
  constexpr size_t BUF_OUT = 65536;
  std::vector<uint8_t> in_buf(BUF_IN);
  std::vector<uint8_t> out_buf(BUF_OUT);

  stream.next_out = out_buf.data();
  stream.avail_out = BUF_OUT;

  // We iterate over entries and write each file as we accumulate bytes
  size_t entry_idx = 0;
  uint64_t entry_remaining = entries.empty() ? 0 : entries[0].size;
  std::ofstream cur_out;

  auto openNextEntry = [&]()
  {
    if(entry_idx >= entries.size())
      return;
    sfs::path dest = dest_dir / entries[entry_idx].filename;
    sfs::create_directories(dest.parent_path());
    cur_out.close();
    cur_out.open(dest, std::ios::binary);
    if(!cur_out)
      throw std::runtime_error("OMOD: cannot create file " + dest.string());
    entry_remaining = entries[entry_idx].size;
  };

  if(!entries.empty())
    openNextEntry();

  auto consumeOutput = [&](const uint8_t* data, size_t available)
  {
    while(available > 0 && entry_idx < entries.size())
    {
      size_t to_write = static_cast<size_t>(std::min((uint64_t)available, entry_remaining));
      if(cur_out.is_open())
        cur_out.write(reinterpret_cast<const char*>(data), to_write);
      data += to_write;
      available -= to_write;
      entry_remaining -= to_write;

      if(entry_remaining == 0)
      {
        cur_out.close();
        ++entry_idx;
        if(entry_idx < entries.size())
          openNextEntry();
      }
    }
  };

  // Prime the decoder with the synthetic 13-byte LZMA-alone header first.
  stream.next_in = alone_header;
  stream.avail_in = 13;

  lzma_action action = LZMA_RUN;

  while(true)
  {
    if(stream.avail_in == 0 && !in.eof())
    {
      in.read(reinterpret_cast<char*>(in_buf.data()), BUF_IN);
      stream.next_in = in_buf.data();
      stream.avail_in = static_cast<size_t>(in.gcount());
      if(in.eof())
        action = LZMA_FINISH;
    }

    ret = lzma_code(&stream, action);

    size_t produced = BUF_OUT - stream.avail_out;
    if(produced > 0)
    {
      consumeOutput(out_buf.data(), produced);
      stream.next_out = out_buf.data();
      stream.avail_out = BUF_OUT;
    }

    if(ret == LZMA_STREAM_END)
      break;
    if(ret != LZMA_OK)
    {
      lzma_end(&stream);
      throw std::runtime_error("OMOD: LZMA decompression failed (lzma_ret=" +
                               std::to_string(static_cast<int>(ret)) + ")");
    }
  }

  lzma_end(&stream);
}

std::vector<std::string> OmodInstaller::tokenizeLine(const std::string& line)
{
  std::vector<std::string> tokens;
  size_t i = 0;
  while(i < line.size())
  {
    while(i < line.size() && line[i] == ' ')
      ++i;
    if(i >= line.size())
      break;
    if(line[i] == '"')
    {
      ++i;
      size_t start = i;
      while(i < line.size() && line[i] != '"')
        ++i;
      tokens.push_back(line.substr(start, i - start));
      if(i < line.size())
        ++i; // skip closing quote
    }
    else if(line[i] == '|')
    {
      // |token| style separator used in some OBMM scripts
      ++i;
      size_t start = i;
      while(i < line.size() && line[i] != '|' && line[i] != '\r')
        ++i;
      tokens.push_back(line.substr(start, i - start));
      if(i < line.size() && line[i] == '|')
        ++i;
    }
    else
    {
      size_t start = i;
      while(i < line.size() && line[i] != ' ')
        ++i;
      tokens.push_back(line.substr(start, i - start));
    }
  }
  return tokens;
}

std::string OmodInstaller::stripQuotes(const std::string& s)
{
  if(s.size() >= 2 && s.front() == '"' && s.back() == '"')
    return s.substr(1, s.size() - 2);
  return s;
}

// ---------------------------------------------------------------------------
// init / parse
// ---------------------------------------------------------------------------

static std::vector<uint8_t> readFile(const sfs::path& path)
{
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if(!f)
    throw std::runtime_error("OMOD: cannot read " + path.string());
  auto size = f.tellg();
  f.seekg(0);
  std::vector<uint8_t> data(static_cast<size_t>(size));
  f.read(reinterpret_cast<char*>(data.data()), size);
  return data;
}

void OmodInstaller::init(const sfs::path& omod_root)
{
  omod_root_ = omod_root;
  parseConfig();
  parseCrc();
  loadScript();
  if(script_type_ == ScriptType::OblivionScript)
    parseScript();
}

void OmodInstaller::parseConfig()
{
  sfs::path cfg_path = omod_root_ / "config";
  if(!sfs::exists(cfg_path))
    return;
  auto data = readFile(cfg_path);
  try
  {
    config_ = readConfigBinary(data);
  }
  catch(const std::exception&)
  {
    // Best-effort: use the filename as mod name
    config_.name = omod_root_.filename().string();
  }
}

void OmodInstaller::parseCrc()
{
  sfs::path data_crc = omod_root_ / "data.crc";
  if(sfs::exists(data_crc))
    file_list_ = readCrcBinary(readFile(data_crc));

  sfs::path plugins_crc = omod_root_ / "plugins.crc";
  if(sfs::exists(plugins_crc))
    plugin_list_ = readCrcBinary(readFile(plugins_crc));
}

void OmodInstaller::loadScript()
{
  sfs::path script_path = omod_root_ / "script";
  if(!sfs::exists(script_path))
  {
    script_type_ = ScriptType::None;
    return;
  }

  auto raw = readFile(script_path);

  // Find the start of human-readable ASCII text (skip binary header bytes if any).
  // Use raw[i] < 0x80 so non-ASCII bytes like 0xFA are treated as header, not text.
  size_t start = 0;
  for(size_t i = 0; i < raw.size(); ++i)
  {
    if((raw[i] >= 0x20 && raw[i] < 0x80) || raw[i] == '\r' || raw[i] == '\n' || raw[i] == '\t')
    {
      start = i;
      break;
    }
  }
  script_text_ = std::string(reinterpret_cast<const char*>(raw.data() + start),
                              raw.size() - start);

  // Detect C# by signature keywords
  if(script_text_.find("using OblivionModManager") != std::string::npos ||
     script_text_.find("class Script : IScript") != std::string::npos ||
     script_text_.find("using System;") != std::string::npos)
  {
    script_type_ = ScriptType::CSharp;
  }
  else
  {
    script_type_ = ScriptType::OblivionScript;
  }
}

// ---------------------------------------------------------------------------
// OBMM script parser
// ---------------------------------------------------------------------------

void OmodInstaller::parseScript()
{
  statements_.clear();
  std::istringstream ss(script_text_);
  std::string line;

  while(std::getline(ss, line))
  {
    // Strip carriage return
    if(!line.empty() && line.back() == '\r')
      line.pop_back();
    // Trim leading whitespace
    size_t first = line.find_first_not_of(" \t");
    if(first == std::string::npos)
      continue;
    line = line.substr(first);
    // Skip comments
    if(line.rfind("//", 0) == 0 || line.rfind(";", 0) == 0)
      continue;
    if(line.empty())
      continue;

    auto tokens = tokenizeLine(line);
    if(tokens.empty())
      continue;

    std::string& cmd = tokens[0];
    // Case-insensitive compare helper
    auto ci_eq = [](const std::string& a, const std::string& b) {
      if(a.size() != b.size())
        return false;
      for(size_t i = 0; i < a.size(); ++i)
        if(std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i]))
          return false;
      return true;
    };

    Statement stmt;
    stmt.args = std::vector<std::string>(tokens.begin() + 1, tokens.end());

    if(ci_eq(cmd, "SelectOne"))
    {
      stmt.type = StmtType::SelectOne;
    }
    else if(ci_eq(cmd, "SelectMany"))
    {
      stmt.type = StmtType::SelectMany;
    }
    else if(ci_eq(cmd, "EndSelect") || ci_eq(cmd, "EndSelectOne") ||
            ci_eq(cmd, "EndSelectMany"))
    {
      stmt.type = StmtType::EndSelect;
    }
    else if(cmd.size() > 1 && cmd[0] == '"')
    {
      // Option line: "name" "description" "image"
      stmt.type = StmtType::Option;
      // Re-tokenize without special treatment
      stmt.args = tokenizeLine(line);
    }
    else if(cmd.size() > 1 && cmd[0] == '|')
    {
      // |name|description| style option line
      stmt.type = StmtType::Option;
      stmt.args = tokenizeLine(line);
    }
    else if(ci_eq(cmd, "If"))
    {
      stmt.type = StmtType::If;
      if(!stmt.args.empty())
      {
        const std::string& var = stmt.args[0];
        if(var.size() > 1 && var[0] == '$')
        {
          try
          {
            stmt.var_index = std::stoi(var.substr(1));
          }
          catch(...)
          {
            stmt.var_index = 0;
          }
        }
      }
    }
    else if(ci_eq(cmd, "ElseIf"))
    {
      stmt.type = StmtType::ElseIf;
      if(!stmt.args.empty())
      {
        const std::string& var = stmt.args[0];
        if(var.size() > 1 && var[0] == '$')
        {
          try
          {
            stmt.var_index = std::stoi(var.substr(1));
          }
          catch(...)
          {
            stmt.var_index = 0;
          }
        }
      }
    }
    else if(ci_eq(cmd, "Else"))
    {
      stmt.type = StmtType::Else;
    }
    else if(ci_eq(cmd, "EndIf"))
    {
      stmt.type = StmtType::EndIf;
    }
    else if(ci_eq(cmd, "CopyDataFile") || ci_eq(cmd, "CopyDataFolder"))
    {
      stmt.type = StmtType::CopyDataFile;
    }
    else if(ci_eq(cmd, "CopyPluginsFile") || ci_eq(cmd, "CopyPlugin") ||
            ci_eq(cmd, "InstallPlugin"))
    {
      stmt.type = StmtType::CopyPluginsFile;
    }
    else if(ci_eq(cmd, "DontInstallDataFile") || ci_eq(cmd, "DontInstallDataFolder"))
    {
      stmt.type = StmtType::DontInstallDataFile;
    }
    else if(ci_eq(cmd, "DontInstallPlugin"))
    {
      stmt.type = StmtType::DontInstallPlugin;
    }
    else if(ci_eq(cmd, "FatalError"))
    {
      stmt.type = StmtType::FatalError;
    }
    else if(ci_eq(cmd, "Return"))
    {
      stmt.type = StmtType::Return;
    }
    else
    {
      stmt.type = StmtType::Unknown;
    }
    statements_.push_back(std::move(stmt));
  }
}

// ---------------------------------------------------------------------------
// Interpreter execution
// ---------------------------------------------------------------------------

void OmodInstaller::executeUntilStep(const std::vector<bool>& selection)
{
  current_step_ = std::nullopt;

  if(script_complete_ || statements_.empty())
    return;

  // Apply selection to vars_ for the current Select block
  if(!selection.empty())
  {
    vars_.resize(selection.size(), false);
    for(size_t i = 0; i < selection.size(); ++i)
      vars_[i] = selection[i];
  }

  // State for If/ElseIf/Else/EndIf processing
  // We use a simple stack: true = executing, false = skipping
  int depth = 0;
  bool executing = true;
  std::vector<std::pair<int, bool>> if_stack; // (depth, was_true_branch_taken)

  auto varIsTrue = [&](int idx) -> bool {
    if(idx <= 0 || idx > (int)vars_.size())
      return false;
    return vars_[idx - 1];
  };

  // Collect options for the current Select block being parsed
  bool in_select = false;
  SelectionStep pending;
  int select_stmt_idx = -1;

  while(current_stmt_ < (int)statements_.size())
  {
    const auto& stmt = statements_[current_stmt_];

    if(stmt.type == StmtType::SelectOne || stmt.type == StmtType::SelectMany)
    {
      if(!in_select)
      {
        // Begin collecting a new Select block
        in_select = true;
        select_stmt_idx = current_stmt_;
        pending = SelectionStep{};
        pending.single_select = (stmt.type == StmtType::SelectOne);
        if(!stmt.args.empty())
          pending.title = stmt.args[0];
      }
      ++current_stmt_;
      continue;
    }

    if(stmt.type == StmtType::Option && in_select)
    {
      SelectOption opt;
      if(stmt.args.size() >= 1)
        opt.name = stmt.args[0];
      if(stmt.args.size() >= 2)
        opt.description = stmt.args[1];
      if(stmt.args.size() >= 3)
        opt.image = stmt.args[2];
      pending.options.push_back(opt);
      ++current_stmt_;
      continue;
    }

    if(stmt.type == StmtType::EndSelect && in_select)
    {
      in_select = false;
      ++current_stmt_;
      if(!pending.options.empty())
      {
        // Suspend execution and return this step to the UI
        current_step_ = pending;
        // Reset vars for the upcoming selection (new frame)
        vars_.assign(pending.options.size(), false);
        return;
      }
      continue;
    }

    // Handle If/ElseIf/Else/EndIf
    if(stmt.type == StmtType::If)
    {
      bool cond = varIsTrue(stmt.var_index);
      if_stack.push_back({ depth, cond });
      if(!executing || !cond)
        executing = false;
      ++current_stmt_;
      continue;
    }
    if(stmt.type == StmtType::ElseIf)
    {
      if(!if_stack.empty())
      {
        bool& taken = if_stack.back().second;
        if(!taken)
        {
          bool cond = varIsTrue(stmt.var_index);
          if(cond)
          {
            taken = true;
            executing = true;
          }
        }
        else
        {
          executing = false;
        }
      }
      ++current_stmt_;
      continue;
    }
    if(stmt.type == StmtType::Else)
    {
      if(!if_stack.empty())
      {
        bool taken = if_stack.back().second;
        executing = !taken;
      }
      ++current_stmt_;
      continue;
    }
    if(stmt.type == StmtType::EndIf)
    {
      if(!if_stack.empty())
        if_stack.pop_back();
      executing = if_stack.empty() || if_stack.back().second;
      ++current_stmt_;
      continue;
    }

    if(stmt.type == StmtType::Return)
    {
      script_complete_ = true;
      return;
    }

    if(executing)
    {
      if(stmt.type == StmtType::CopyDataFile || stmt.type == StmtType::CopyPluginsFile)
      {
        if(stmt.args.size() >= 2)
        {
          std::string src = stmt.args[0];
          std::string dst = stmt.args[1];
          std::replace(src.begin(), src.end(), '\\', '/');
          std::replace(dst.begin(), dst.end(), '\\', '/');
          install_files_.push_back({ sfs::path(src), sfs::path(dst) });
        }
        else if(stmt.args.size() == 1)
        {
          std::string src = stmt.args[0];
          std::replace(src.begin(), src.end(), '\\', '/');
          install_files_.push_back({ sfs::path(src), sfs::path(src) });
        }
      }
      else if(stmt.type == StmtType::DontInstallDataFile ||
              stmt.type == StmtType::DontInstallPlugin)
      {
        if(!stmt.args.empty())
        {
          std::string name = stmt.args[0];
          std::replace(name.begin(), name.end(), '\\', '/');
          std::transform(name.begin(), name.end(), name.begin(),
                         [](unsigned char c){ return std::tolower(c); });
          if(stmt.type == StmtType::DontInstallDataFile)
            excluded_files_.push_back(name);
          else
            excluded_plugins_.push_back(name);
        }
      }
      else if(stmt.type == StmtType::FatalError)
      {
        script_complete_ = true;
        return;
      }
    }

    ++current_stmt_;
  }

  script_complete_ = true;
}

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

void OmodInstaller::decompressData()
{
  if(data_decompressed_)
    return;

  sfs::path files_root = omod_root_ / "files";
  sfs::create_directories(files_root);

  if(sfs::exists(omod_root_ / "data") && !file_list_.empty())
    decompressLzma(omod_root_ / "data", file_list_, files_root);

  if(sfs::exists(omod_root_ / "plugins") && !plugin_list_.empty())
    decompressLzma(omod_root_ / "plugins", plugin_list_, files_root);

  data_decompressed_ = true;
}

bool OmodInstaller::hasSteps() const
{
  if(script_type_ == ScriptType::CSharp || script_type_ == ScriptType::None)
    return false;
  // Check if any SelectOne/SelectMany exists in statements
  for(const auto& stmt : statements_)
    if(stmt.type == StmtType::SelectOne || stmt.type == StmtType::SelectMany)
      return true;
  return false;
}

bool OmodInstaller::advance(const std::vector<bool>& selection)
{
  if(script_complete_)
    return false;

  if(current_step_)
  {
    // Record the step being completed with its selection before advancing
    history_.push_back({ current_stmt_, *current_step_, selection });
  }

  executeUntilStep(selection);
  return current_step_.has_value();
}

std::optional<std::pair<std::vector<bool>, SelectionStep>> OmodInstaller::back()
{
  if(history_.empty())
    return std::nullopt;

  // Pop the step we're going back to
  auto record = history_.back();
  history_.pop_back();

  // Save remaining history (steps before the one we're going back to)
  auto saved_history = history_;

  // Full reset
  current_stmt_ = 0;
  script_complete_ = false;
  current_step_ = std::nullopt;
  install_files_.clear();
  excluded_files_.clear();
  excluded_plugins_.clear();
  vars_.clear();
  history_.clear();

  // Re-run from start, applying history selections up to (but not including) the popped step
  // First execution: no selection, runs until first step
  executeUntilStep({});
  for(const auto& h : saved_history)
  {
    if(!current_step_)
      break;
    history_.push_back({ current_stmt_, *current_step_, h.selection });
    executeUntilStep(h.selection);
  }

  // Restore the step we went back to as the current step
  current_step_ = record.step;

  return std::make_pair(record.selection, record.step);
}

std::vector<std::pair<sfs::path, sfs::path>> OmodInstaller::getInstallationFiles(
  const std::vector<bool>& final_selection)
{
  if(script_type_ == ScriptType::None || script_type_ == ScriptType::CSharp)
  {
    // Install all files
    std::vector<std::pair<sfs::path, sfs::path>> result;
    for(const auto& entry : file_list_)
      result.push_back({ entry.filename, entry.filename });
    for(const auto& entry : plugin_list_)
      result.push_back({ entry.filename, entry.filename });
    return result;
  }

  // Apply any remaining selection and finish execution
  if(current_step_ && !final_selection.empty())
  {
    history_.push_back({ current_stmt_, *current_step_, final_selection });
    executeUntilStep(final_selection);
  }
  else if(!script_complete_)
  {
    executeUntilStep({});
  }

  // If the script never issued an explicit CopyDataFile, OBMM's default is to
  // install everything from file_list_ / plugin_list_ minus any DontInstallDataFile
  // exclusions.  This handles scripts that only use DontInstallDataFile.
  if(install_files_.empty())
  {
    auto isExcluded = [&](const sfs::path& p, const std::vector<std::string>& excl) -> bool
    {
      std::string norm = p.string();
      std::replace(norm.begin(), norm.end(), '\\', '/');
      std::transform(norm.begin(), norm.end(), norm.begin(),
                     [](unsigned char c){ return std::tolower(c); });
      return std::find(excl.begin(), excl.end(), norm) != excl.end();
    };

    std::vector<std::pair<sfs::path, sfs::path>> result;
    for(const auto& entry : file_list_)
      if(!isExcluded(entry.filename, excluded_files_))
        result.push_back({ entry.filename, entry.filename });
    for(const auto& entry : plugin_list_)
      if(!isExcluded(entry.filename, excluded_plugins_))
        result.push_back({ entry.filename, entry.filename });
    return result;
  }

  return install_files_;
}

sfs::path OmodInstaller::getImagePath() const
{
  sfs::path img = omod_root_ / "image";
  if(sfs::exists(img))
    return img;
  return {};
}

sfs::path OmodInstaller::getFilesRoot() const
{
  return omod_root_ / "files";
}

} // namespace omod
