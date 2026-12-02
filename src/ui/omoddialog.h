/*!
 * \file omoddialog.h
 * \brief Header for the OmodDialog class.
 */

#pragma once

#include "../core/importmodinfo.h"
#include "../core/omod/omodinstaller.h"
#include <QButtonGroup>
#include <QDialog>
#include <filesystem>


namespace Ui
{
class OmodDialog;
}

/*!
 * \brief Dialog used to interact with an OmodInstaller.
 *
 * Shows mod metadata, displays SelectOne/SelectMany steps for OBMM scripts,
 * or shows a warning for C# scripts. On completion emits addModAccepted.
 */
class OmodDialog : public QDialog
{
  Q_OBJECT

public:
  /*!
   * \brief Initializes the UI.
   * \param parent Parent of this widget.
   */
  explicit OmodDialog(QWidget* parent = nullptr);
  /*! \brief Deletes the UI. */
  ~OmodDialog();

  /*!
   * \brief Initializes the dialog and decompresses the OMOD data.
   * \param omod_root Directory produced by extracting the .omod ZIP.
   * \param info Contains necessary data to install the mod upon dialog completion.
   * \param app_id Application for which the new mod is to be installed.
   */
  void setupDialog(const std::filesystem::path& omod_root,
                   const ImportModInfo& info,
                   int app_id);

  /*!
   * \brief Returns pairs of source (relative to omod files/) and destination
   * paths selected during installation.
   */
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> getResult() const;

  /*!
   * \brief True if the dialog has interactive selection steps to show.
   * False for C# scripts or no-script OMODs (result is immediately available).
   */
  bool hasSteps() const;

private:
  Ui::OmodDialog* ui;
  std::unique_ptr<omod::OmodInstaller> installer_;
  std::optional<omod::SelectionStep> cur_step_;
  QList<QButtonGroup*> button_groups_;
  QPushButton* next_button_;
  QPushButton* back_button_;
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> result_;
  bool has_no_steps_ = false;
  ImportModInfo import_mod_info_;
  int app_id_ = 0;
  bool dialog_completed_ = false;

  /*! \brief Renders the current SelectionStep in the scroll area. */
  void updateInstallStep(
    std::optional<std::pair<std::vector<bool>, omod::SelectionStep>> prev_step = {});
  /*! \brief Returns current button selections as a flat bool vector. */
  std::vector<bool> getSelection() const;
  /*! \brief Updates next_button_ text between "Next" and "Finish". */
  void updateNextButton();

  void closeEvent(QCloseEvent* event) override;
  void reject() override;

private slots:
  void onNextButtonPressed();
  void onBackButtonPressed();
  void on_buttonBox_rejected();

signals:
  /*!
   * \brief Signals dialog completion.
   * \param app_id Application for which the new mod is to be installed.
   * \param info Contains all data needed to install the mod.
   */
  void addModAccepted(int app_id, ImportModInfo info);
  /*! \brief Signals mod installation has been aborted. */
  void addModAborted();
};
