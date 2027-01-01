#pragma once

#include <windows.h>
#include <string>

namespace stuttometer::gui {

// Display the modal Settings Dialog window
void ShowSettingsDialog(HWND hParent);

// Re-apply fonts dynamically to all settings dialog child controls on DPI change
void settings_dialog_apply_fonts(HWND hDlg);

// %LOCALAPPDATA%\Stuttometer\Reports, or empty if it cannot be found
std::wstring resolve_default_reports_dir();

} // namespace stuttometer::gui
