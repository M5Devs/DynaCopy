// DynaCopy - small cross-platform folder picker used by the GUI.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DYNACOPY_GUI_FOLDER_PICKER_H
#define DYNACOPY_GUI_FOLDER_PICKER_H

#include <string>

namespace dynacopy {
namespace gui {

/// Shows a native/lightweight folder chooser. Returns true and fills @p path
/// when the user selects a folder. Safe to call from the GUI thread only.
bool pick_folder(std::string& path);

}  // namespace gui
}  // namespace dynacopy

#endif  // DYNACOPY_GUI_FOLDER_PICKER_H
