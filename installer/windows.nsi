; TiVoTool Windows installer.
; makensis -DARCH=x86_64|x86 -DVERSION=x.y.z -DSRC=<folder> -DOUTFILE=<setup.exe> installer/windows.nsi
Unicode true
!include MUI2.nsh
!include x64.nsh

!ifndef ARCH | VERSION | SRC | OUTFILE
  !error "define ARCH, VERSION, SRC and OUTFILE"
!endif

!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\TiVoTool"

Name "TiVoTool"
Caption "TiVoTool ${VERSION} Setup"
OutFile "${OUTFILE}"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
!if "${ARCH}" == "x86"
  InstallDir "$PROGRAMFILES\TiVoTool"
!else
  InstallDir "$PROGRAMFILES64\TiVoTool"
!endif
InstallDirRegKey HKLM "Software\TiVoTool" "InstallDir"
BrandingText "TiVoTool ${VERSION}"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\TiVoTool.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start TiVoTool"
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
!if "${ARCH}" == "x86_64"
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "This installer is for 64-bit Windows. Use the x86 installer on 32-bit Windows."
    Abort
  ${EndIf}
  SetRegView 64
!endif
FunctionEnd

Function un.onInit
!if "${ARCH}" == "x86_64"
  SetRegView 64
!endif
FunctionEnd

Section "TiVoTool" SecApp
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "${SRC}\*.*"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\TiVoTool.lnk" "$INSTDIR\TiVoTool.exe"
  WriteRegStr HKLM "Software\TiVoTool" "InstallDir" "$INSTDIR"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayName" "TiVoTool"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINST_KEY}" "Publisher" "TiVoTool"
  WriteRegStr HKLM "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\TiVoTool.exe"
  WriteRegStr HKLM "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
SectionEnd

Section /o "Desktop shortcut" SecDesktop
  CreateShortcut "$DESKTOP\TiVoTool.lnk" "$INSTDIR\TiVoTool.exe"
SectionEnd

Section "Uninstall"
  Delete "$INSTDIR\TiVoTool.exe"
  Delete "$INSTDIR\tivotool-cli.exe"
  Delete "$INSTDIR\LICENSE.txt"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\TiVoTool.lnk"
  Delete "$DESKTOP\TiVoTool.lnk"
  DeleteRegKey HKLM "${UNINST_KEY}"
  DeleteRegKey HKLM "Software\TiVoTool"
SectionEnd
