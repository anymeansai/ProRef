; ProRef for Windows: installs the VST3 into the standard folder that every Windows host scans,
; C:\Program Files\Common Files\VST3. Built by the GitHub Actions workflow with Inno Setup 6:
;   python3 tools/render-legal.py <legal>
;   iscc /DAppVersion=0.1.0 /DSourceDir=<folder holding ProRef.vst3> /DLegalDir=<legal> /DOutputDir=<dist> installer\ProRef.iss
; The user must accept the End User Licence Agreement (legal/EULA.md) and is shown the privacy policy
; (legal/PRIVACY.md) before anything is installed; both, and the third-party notices, are also installed
; as files to read (and removed again by the uninstaller).

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\build\ProRef_artefacts\Release\VST3"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif
; LegalDir: what tools/render-legal.py wrote (EULA.rtf, PRIVACY.rtf, EULA.html, PRIVACY.html,
; THIRD_PARTY_NOTICES.html). DocsDir: where the readable copies are installed.
#ifndef LegalDir
  #define LegalDir "..\build\legal"
#endif
#define DocsDir "{commonpf64}\AnyMeans Audio\ProRef"

[Setup]
; Never change the AppId: Windows uses it to recognise an installed ProRef when it is updated or removed.
AppId={{D9E585A5-DB31-4E41-93EE-45AE5FB6719D}
AppName=ProRef
AppVersion={#AppVersion}
AppVerName=ProRef {#AppVersion}
AppPublisher=AnyMeans Audio
AppCopyright=Copyright © 2026 AnyMeans Audio. All rights reserved.
AppPublisherURL=https://anymeansaudio.com
AppSupportURL=mailto:support@anymeansaudio.com
DefaultDirName={commoncf64}\VST3
LicenseFile={#LegalDir}\EULA.rtf
InfoBeforeFile={#LegalDir}\PRIVACY.rtf
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableReadyPage=no
Uninstallable=yes
UninstallDisplayName=ProRef (VST3)
UninstallFilesDir={commonappdata}\AnyMeans\ProRef\uninstall
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Windows 10 version 1607 (build 14393) or later: the oldest Windows the plug-in loads on, the
; minimum of the JUCE it is built with (8.0.13 and later).
MinVersion=10.0.14393
OutputDir={#OutputDir}
OutputBaseFilename=ProRef-{#AppVersion}-Windows-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
VersionInfoVersion={#AppVersion}
VersionInfoCompany=AnyMeans Audio
VersionInfoProductName=ProRef

[Messages]
WizardInfoBefore=Privacy Policy
InfoBeforeLabel=Please read the following privacy policy before continuing.
FinishedLabel=ProRef is installed in the VST3 folder. Rescan plug-ins in your DAW to find it.

[InstallDelete]
; A clean copy every time: nothing left over from an earlier version inside the bundle.
Type: filesandordirs; Name: "{commoncf64}\VST3\ProRef.vst3"

[Files]
Source: "{#SourceDir}\ProRef.vst3\*"; DestDir: "{commoncf64}\VST3\ProRef.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#LegalDir}\EULA.html"; DestDir: "{#DocsDir}"; DestName: "EULA.html"; Flags: ignoreversion
Source: "{#LegalDir}\PRIVACY.html"; DestDir: "{#DocsDir}"; DestName: "Privacy Policy.html"; Flags: ignoreversion
Source: "{#LegalDir}\THIRD_PARTY_NOTICES.html"; DestDir: "{#DocsDir}"; DestName: "Third-Party Notices.html"; Flags: ignoreversion

[UninstallDelete]
Type: filesandordirs; Name: "{commoncf64}\VST3\ProRef.vst3"
Type: dirifempty; Name: "{#DocsDir}"
Type: dirifempty; Name: "{commonpf64}\AnyMeans Audio"
