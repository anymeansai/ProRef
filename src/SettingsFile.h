#pragma once

#include <juce_data_structures/juce_data_structures.h>

// The per-user settings file (ProRef.settings): the look and the window size (ui::Preferences) and the
// update check (update::UpdateChecker). Both read and write it on the message thread, each through a
// juce::PropertiesFile of its own that reloads the file before every change, so that neither loses
// what the other (or another process) has stored.

namespace proref::settings
{

/** The name of the lock that every process takes around reading or writing the file. */
inline constexpr const char* lockName = "com.anymeans.proref.settings";

/** Where the file is (~/Library/Application Support/Anymeans/ProRef.settings on a Mac, %APPDATA%\Anymeans
    on Windows, ~/.config/Anymeans on Linux) and how it is stored. The caller adds the process lock.
*/
inline juce::PropertiesFile::Options fileOptions()
{
    juce::PropertiesFile::Options options;
    options.applicationName = "ProRef";
    options.filenameSuffix = ".settings";
   #if JUCE_LINUX || JUCE_BSD
    options.folderName = ".config/Anymeans";
   #else
    options.folderName = "Anymeans";
   #endif
    options.osxLibrarySubFolder = "Application Support";
    options.commonToAllUsers = false;
    options.ignoreCaseOfKeyNames = false;
    options.doNotSave = false;
    options.millisecondsBeforeSaving = -1;   // written explicitly, straight after each change
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    return options;
}

inline juce::File file()
{
    return fileOptions().getDefaultFile();
}

} // namespace proref::settings
