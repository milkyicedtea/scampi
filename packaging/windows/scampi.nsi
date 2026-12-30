; Per-user installer: no UAC prompt, files in %LOCALAPPDATA%\Programs\Scampi.
; build.ps1 passes VERSION, STAGE (the deployed bin/ and share/) and OUTFILE.
Unicode true
ManifestDPIAware true
RequestExecutionLevel user
SetCompressor /SOLID lzma

!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "WinVer.nsh"
!include "x64.nsh"

!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Scampi"

Name "Scampi"
OutFile "${OUTFILE}"
; No directory page: the uninstaller deletes bin and share recursively, which
; is only safe in a folder that belongs to Scampi.
InstallDir "$LOCALAPPDATA\Programs\Scampi"

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "Scampi"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "Scampi installer"
VIAddVersionKey "LegalCopyright" "GPL-3.0-or-later"

!define MUI_ICON "..\..\assets\scampi.ico"
!define MUI_UNICON "..\..\assets\scampi.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\bin\scampi.exe"

!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Italian"

LangString Unsupported ${LANG_ENGLISH} "Scampi needs 64-bit Windows 10 or later."
LangString Unsupported ${LANG_ITALIAN} "Scampi richiede Windows 10 o successivo a 64 bit."
LangString CloseScampi ${LANG_ENGLISH} "Close Scampi to continue."
LangString CloseScampi ${LANG_ITALIAN} "Chiudi Scampi per continuare."
LangString DesktopShortcut ${LANG_ENGLISH} "Desktop shortcut"
LangString DesktopShortcut ${LANG_ITALIAN} "Collegamento sul desktop"

; Windows refuses to open a running executable for writing.
!macro RequireClosed
    retry:
    ${If} ${FileExists} "$INSTDIR\bin\scampi.exe"
        ClearErrors
        FileOpen $0 "$INSTDIR\bin\scampi.exe" a
        ${If} ${Errors}
            MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "$(CloseScampi)" /SD IDCANCEL IDRETRY retry
            Abort
        ${EndIf}
        FileClose $0
    ${EndIf}
!macroend

Function .onInit
    ${IfNot} ${RunningX64}
    ${OrIfNot} ${AtLeastWin10}
        MessageBox MB_OK|MB_ICONSTOP "$(Unsupported)" /SD IDOK
        Abort
    ${EndIf}
FunctionEnd

Section "Scampi"
    SectionIn RO
    !insertmacro RequireClosed

    ; Upgrades must not keep libraries the new version no longer ships.
    RMDir /r "$INSTDIR\bin"
    RMDir /r "$INSTDIR\share"
    SetOutPath "$INSTDIR"
    File /r "${STAGE}\*"
    WriteUninstaller "$INSTDIR\uninstall.exe"

    ; The shortcut starts in the current output path.
    SetOutPath "$INSTDIR\bin"
    CreateShortcut "$SMPROGRAMS\Scampi.lnk" "$INSTDIR\bin\scampi.exe"

    WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "Scampi"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\bin\scampi.exe"
    WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "Scampi contributors"
    WriteRegStr HKCU "${UNINST_KEY}" "URLInfoAbout" "https://github.com/milkyicedtea/scampi"
    WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
    WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
    WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
    ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
    WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" $0
SectionEnd

Section "$(DesktopShortcut)"
    CreateShortcut "$DESKTOP\Scampi.lnk" "$INSTDIR\bin\scampi.exe"
SectionEnd

; Connections and settings (%LOCALAPPDATA%\Scampi, %APPDATA%\Scampi) stay.
Section "Uninstall"
    !insertmacro RequireClosed
    Delete "$SMPROGRAMS\Scampi.lnk"
    Delete "$DESKTOP\Scampi.lnk"
    RMDir /r "$INSTDIR\bin"
    RMDir /r "$INSTDIR\share"
    Delete "$INSTDIR\uninstall.exe"
    RMDir "$INSTDIR"
    DeleteRegKey HKCU "${UNINST_KEY}"
SectionEnd
