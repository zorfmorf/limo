/*!
 * \file omoddialog.cpp
 * \brief Implementation of the OmodDialog class.
 */

#include "omoddialog.h"
#include "fomodcheckbox.h"
#include "fomodradiobutton.h"
#include "ui_omoddialog.h"
#include <QCheckBox>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>

namespace sfs = std::filesystem;


OmodDialog::OmodDialog(QWidget* parent) : QDialog(parent), ui(new Ui::OmodDialog)
{
  ui->setupUi(this);
  installer_ = std::make_unique<omod::OmodInstaller>();

  next_button_ = new QPushButton(this);
  back_button_ = new QPushButton(this);
  back_button_->setText("Back");
  back_button_->setVisible(false);
  ui->buttonBox->addButton(back_button_, QDialogButtonBox::ApplyRole);
  ui->buttonBox->addButton(next_button_, QDialogButtonBox::ApplyRole);

  connect(next_button_, &QPushButton::pressed, this, &OmodDialog::onNextButtonPressed);
  connect(back_button_, &QPushButton::pressed, this, &OmodDialog::onBackButtonPressed);
}

OmodDialog::~OmodDialog()
{
  delete ui;
}

void OmodDialog::setupDialog(const sfs::path& omod_root,
                             const ImportModInfo& info,
                             int app_id)
{
  dialog_completed_ = false;
  import_mod_info_ = info;
  app_id_ = app_id;
  back_button_->setVisible(false);

  installer_->init(omod_root);
  installer_->decompressData();

  const auto& cfg = installer_->getConfig();
  if(!cfg.name.empty())
    setWindowTitle(QString("OMOD Installer — ") + cfg.name.c_str());

  // Show mod image if available
  sfs::path img = installer_->getImagePath();
  if(!img.empty())
  {
    QPixmap pixmap(img.string().c_str());
    if(!pixmap.isNull())
      ui->image_label->setPixmap(
        pixmap.scaled({ std::min(512, pixmap.width()), pixmap.height() }, Qt::KeepAspectRatio));
  }

  omod::ScriptType stype = installer_->getScriptType();

  if(stype == omod::ScriptType::CSharp)
  {
    ui->warning_label->setText(
      "<b>Note:</b> This OMOD uses a C# installation script which cannot be "
      "executed automatically. All files will be installed.");
    ui->warning_label->setVisible(true);
    ui->group_area->setVisible(false);
  }

  has_no_steps_ = !installer_->hasSteps();

  if(!has_no_steps_)
  {
    installer_->advance({});
    cur_step_ = installer_->currentStep();
    updateInstallStep();
    updateNextButton();
  }
  else
  {
    updateInstallStep();
    updateNextButton();
  }
}

std::vector<std::pair<sfs::path, sfs::path>> OmodDialog::getResult() const
{
  return result_;
}

bool OmodDialog::hasSteps() const
{
  return !has_no_steps_;
}

void OmodDialog::updateInstallStep(
  std::optional<std::pair<std::vector<bool>, omod::SelectionStep>> prev_step)
{
  if(has_no_steps_)
  {
    result_ = installer_->getInstallationFiles({});
    return;
  }

  if(prev_step)
    cur_step_ = prev_step->second;
  else
    cur_step_ = installer_->currentStep();

  if(!cur_step_)
    return;

  delete ui->group_area->takeWidget();
  qDeleteAll(button_groups_.begin(), button_groups_.end());
  button_groups_.clear();

  auto frame = new QFrame();
  ui->group_area->setWidget(frame);
  auto group_layout = new QVBoxLayout();
  frame->setLayout(group_layout);

  auto title_label = new QLabel();
  title_label->setText(QString("## ") + cur_step_->title.c_str());
  title_label->setTextFormat(Qt::MarkdownText);
  group_layout->addWidget(title_label);

  auto button_group = new QButtonGroup(this);
  auto box = new QGroupBox();
  box->setTitle(cur_step_->single_select ? "[Select One]" : "[Select Many]");
  auto box_layout = new QVBoxLayout();
  box->setLayout(box_layout);

  if(!cur_step_->single_select)
    button_group->setExclusive(false);

  int idx = 0;
  for(const auto& opt : cur_step_->options)
  {
    QAbstractButton* btn;
    sfs::path img_path;
    if(!opt.image.empty())
      img_path = installer_->getFilesRoot() / opt.image;

    if(cur_step_->single_select)
      btn = new FomodRadioButton(opt.name.c_str(),
                                 opt.description.c_str(),
                                 img_path.string().c_str(),
                                 ui->description_label,
                                 ui->image_label);
    else
      btn = new FomodCheckBox(opt.name.c_str(),
                              opt.description.c_str(),
                              img_path.string().c_str(),
                              ui->description_label,
                              ui->image_label);

    if(prev_step && idx < (int)prev_step->first.size())
      btn->setChecked(prev_step->first[idx]);
    else if(cur_step_->single_select && idx == 0)
      btn->setChecked(true);

    box_layout->addWidget(btn);
    button_group->addButton(btn, idx);
    ++idx;
  }

  button_groups_.append(button_group);
  group_layout->addWidget(box);
  group_layout->addStretch();

  updateNextButton();
}

std::vector<bool> OmodDialog::getSelection() const
{
  std::vector<bool> sel;
  for(auto* bg : button_groups_)
    for(auto* btn : static_cast<const QList<QAbstractButton*>>(bg->buttons()))
      sel.push_back(btn->isChecked());
  return sel;
}

void OmodDialog::updateNextButton()
{
  next_button_->setEnabled(true);
  next_button_->setText(installer_->currentStep().has_value() ? "Next" : "Finish");
}

void OmodDialog::closeEvent(QCloseEvent* event)
{
  if(dialog_completed_)
    return;
  dialog_completed_ = true;
  emit addModAborted();
  QDialog::reject();
}

void OmodDialog::reject()
{
  if(dialog_completed_)
    return;
  dialog_completed_ = true;
  emit addModAborted();
  QDialog::reject();
}

void OmodDialog::onNextButtonPressed()
{
  if(dialog_completed_)
    return;

  ui->description_label->setText("");
  ui->image_label->setPixmap({});

  auto selection = getSelection();

  bool more = installer_->advance(selection);
  if(more)
  {
    cur_step_ = installer_->currentStep();
    updateInstallStep();
    if(installer_->canGoBack())
      back_button_->setVisible(true);
    updateNextButton();
  }
  else
  {
    dialog_completed_ = true;
    result_ = installer_->getInstallationFiles(selection);
    import_mod_info_.files = result_;
    emit addModAccepted(app_id_, import_mod_info_);
    accept();
  }
}

void OmodDialog::onBackButtonPressed()
{
  auto prev = installer_->back();
  if(prev)
  {
    updateInstallStep(prev);
    if(!installer_->canGoBack())
      back_button_->setVisible(false);
    updateNextButton();
  }
}

void OmodDialog::on_buttonBox_rejected()
{
  if(dialog_completed_)
    return;
  dialog_completed_ = true;
  emit addModAborted();
}
