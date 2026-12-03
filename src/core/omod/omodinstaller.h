/*!
 * \file omodinstaller.h
 * \brief Header for the OmodInstaller class.
 */

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>


namespace omod
{
/*! \brief Metadata parsed from an OMOD config binary. */
struct OmodConfig
{
  std::string name;
  int version_major = 0;
  int version_minor = 0;
  std::string author;
  std::string email;
  std::string website;
  std::string description;
};

/*! \brief One entry from a data.crc / plugins.crc file. */
struct CrcEntry
{
  std::filesystem::path filename; // forward-slash path
  uint32_t crc = 0;
  uint64_t size = 0;
};

/*! \brief OBMM script type. */
enum class ScriptType
{
  None,
  OblivionScript,
  CSharp
};

/*! \brief One option within a SelectOne / SelectMany step. */
struct SelectOption
{
  std::string name;
  std::string description;
  std::string image;
};

/*! \brief One interactive step produced by the OBMM script interpreter. */
struct SelectionStep
{
  /*! \brief True if this is a SelectOne (radio), false = SelectMany (checkboxes). */
  bool single_select = true;
  std::string title;
  std::vector<SelectOption> options;
};

/*!
 * \brief Parses an OMOD archive root directory and optionally interprets its
 * installation script to produce a list of files to install.
 *
 * Usage:
 * 1. Call init() with the directory produced by extracting the .omod ZIP.
 * 2. Call decompressData() to unpack the LZMA data blob into files/.
 * 3. For scripts: call advance() repeatedly, showing each SelectionStep in the UI,
 *    until hasSteps() is false. Then call getInstallationFiles().
 * 4. For C# scripts or no script: call getInstallationFiles() directly (all files).
 */
class OmodInstaller
{
public:
  OmodInstaller() = default;

  /*!
   * \brief Parses the OMOD directory: config, data.crc, script type.
   * Does NOT decompress the LZMA data yet.
   * \param omod_root Directory produced by extracting the .omod ZIP.
   */
  void init(const std::filesystem::path& omod_root);

  /*!
   * \brief Decompresses the LZMA 'data' blob and writes individual files
   * into omod_root/files/ according to data.crc.
   * Also decompresses 'plugins' into omod_root/files/ if present.
   */
  void decompressData();

  /*! \brief Config metadata parsed from the binary config file. */
  const OmodConfig& getConfig() const { return config_; }
  /*! \brief Detected script type. */
  ScriptType getScriptType() const { return script_type_; }

  /*!
   * \brief True if the script has at least one SelectOne/SelectMany step.
   * Always false for C# scripts and no-script OMODs.
   */
  bool hasSteps() const;

  /*! \brief The current SelectionStep, if any. Valid after advance() returns true. */
  std::optional<SelectionStep> currentStep() const { return current_step_; }

  /*!
   * \brief Advance interpreter past the most recent SelectionStep using the
   * given selection, then execute until the next SelectionStep or end.
   * \param selection For the current step: for each option, true if selected.
   * \return True if a next step is now available (currentStep() is set).
   */
  bool advance(const std::vector<bool>& selection = {});

  /*! \brief True if there is a previous step to go back to. */
  bool canGoBack() const { return !history_.empty(); }

  /*!
   * \brief Step back to the previous SelectionStep, returning its data.
   * \return Pair of (previous selection, previous step), or empty if at start.
   */
  std::optional<std::pair<std::vector<bool>, SelectionStep>> back();

  /*!
   * \brief Returns file pairs (source relative to files/, destination relative
   * to the game's Data directory) based on the completed script execution.
   * Call only after advance() returns false (script complete) or when
   * hasSteps() is false (no script / C# script).
   * \param final_selection Selection for the last step, if still pending.
   */
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> getInstallationFiles(
    const std::vector<bool>& final_selection = {});

  /*! \brief Path to the extracted image file, or empty if none. */
  std::filesystem::path getImagePath() const;
  /*! \brief Root directory where decompressed mod files live (omod_root/files). */
  std::filesystem::path getFilesRoot() const;

private:
  OmodConfig config_;
  std::vector<CrcEntry> file_list_;
  std::vector<CrcEntry> plugin_list_;
  ScriptType script_type_ = ScriptType::None;
  std::string script_text_;
  std::filesystem::path omod_root_;
  bool data_decompressed_ = false;

  // --- Script interpreter state ---

  enum class StmtType
  {
    SelectOne,
    SelectMany,
    Option,     // option line within a Select block
    EndSelect,
    If,
    ElseIf,
    Else,
    EndIf,
    CopyDataFile,
    CopyPluginsFile,
    DontInstallDataFile,
    DontInstallPlugin,
    FatalError,
    Return,
    Unknown
  };

  struct Statement
  {
    StmtType type = StmtType::Unknown;
    std::vector<std::string> args;
    int var_index = 0; // for If/ElseIf: 1-based variable index
  };

  std::vector<Statement> statements_;
  int current_stmt_ = 0;
  std::vector<bool> vars_; // $1 = vars_[0], $2 = vars_[1], …
  bool script_complete_ = false;
  std::optional<SelectionStep> current_step_;
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> install_files_;
  std::vector<std::string> excluded_files_;   // normalised (lower, forward-slash)
  std::vector<std::string> excluded_plugins_; // normalised

  struct StepRecord
  {
    int stmt_index;      // statement index right before the Select block
    SelectionStep step;
    std::vector<bool> selection;
  };
  std::vector<StepRecord> history_;

  void parseConfig();
  void parseCrc();
  void loadScript();
  void parseScript();
  void executeUntilStep(const std::vector<bool>& selection = {});

  static std::vector<CrcEntry> readCrcBinary(const std::vector<uint8_t>& data);
  static OmodConfig readConfigBinary(const std::vector<uint8_t>& data);
  static std::string readNetString(const uint8_t*& ptr, const uint8_t* end);
  static int32_t readInt32LE(const uint8_t*& ptr);
  static uint64_t readUInt64LE(const uint8_t*& ptr);
  static void decompressLzma(const std::filesystem::path& src,
                              const std::vector<CrcEntry>& entries,
                              const std::filesystem::path& dest_dir);
  static std::vector<std::string> tokenizeLine(const std::string& line);
  static std::string stripQuotes(const std::string& s);
};

} // namespace omod
