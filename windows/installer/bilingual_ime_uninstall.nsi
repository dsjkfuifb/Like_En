; Like_En Standalone Root Uninstaller Script
; Light Futuristic UI + Safe TSF Handoff (prevents taskbar IME indicator freeze)
; Compiles directly to D:\bilingual-ime\Like_En-0.1.0-uninstall.exe
; Works both interactively (Welcome -> Progress -> Finish) and silently (/S).

!include LogicLib.nsh
!include MUI2.nsh

Unicode true

!ifndef BIME_VERSION
!define BIME_VERSION "0.1.0"
!endif

!ifndef OUT_FILE
!define OUT_FILE "..\..\Like_En-${BIME_VERSION}-uninstall.exe"
!endif

!define REG_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Like_En"
!define LEGACY_BIME_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BilingualIME"
!define LEGACY_WEASEL_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Weasel"

Name "卸载 Like_En ${BIME_VERSION}"
OutFile "${OUT_FILE}"

VIProductVersion "${BIME_VERSION}.0"
VIAddVersionKey /LANG=2052 "ProductName" "Like_En Uninstaller"
VIAddVersionKey /LANG=2052 "CompanyName" "Like_En"
VIAddVersionKey /LANG=2052 "LegalCopyright" "GPL-3.0 / CC-BY-4.0 / Apache-2.0 / CC-BY-SA-4.0"
VIAddVersionKey /LANG=2052 "FileDescription" "Like_En Standalone Uninstaller"
VIAddVersionKey /LANG=2052 "FileVersion" "${BIME_VERSION}"

;--------------------------------
; Light Futuristic MUI2 Visual Theme

!define MUI_ICON "..\third_party\weasel\resource\weasel.ico"
!define MUI_BGCOLOR "F5F9FF"
!define MUI_TEXTCOLOR "0F172A"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "assets\like_en_uninstall_header.bmp"
!define MUI_HEADER_TRANSPARENT_TEXT
!define MUI_WELCOMEFINISHPAGE_BITMAP "assets\like_en_uninstall_sidebar.bmp"

!define MUI_WELCOMEPAGE_TITLE_3LINES
!define MUI_WELCOMEPAGE_TITLE "$(UNINST_WELCOMETITLE)"
!define MUI_WELCOMEPAGE_TEXT "$(UNINST_WELCOMETEXT)"

!define MUI_FINISHPAGE_TITLE_3LINES
!define MUI_FINISHPAGE_TITLE "$(UNINST_FINISHTITLE)"
!define MUI_FINISHPAGE_TEXT "$(UNINST_FINISHTEXT)"

SetCompressor zlib
RequestExecutionLevel admin

;--------------------------------
; Pages

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

;--------------------------------
; Languages

!insertmacro MUI_LANGUAGE "SimpChinese"
LangString DISPLAYNAME ${LANG_SIMPCHINESE} "Like_En 智能双语输入法"
LangString LEGACY_DISPLAYNAME ${LANG_SIMPCHINESE} "Bilingual-IME 双语伴随输入法"
LangString UNINST_WELCOMETITLE ${LANG_SIMPCHINESE} "卸载 Like_En ${BIME_VERSION}"
LangString UNINST_WELCOMETEXT ${LANG_SIMPCHINESE} "本向导将安全、彻底地从您的计算机移除 Like_En 智能双语输入法。$\r$\n$\r$\n卸载前会自动执行以下保护：$\r$\n  • 先将当前系统键盘平滑切回原有输入法，避免右下角输入法图标消失或卡顿$\r$\n  • 注销输入法 COM/TSF 服务并停止后台翻译进程$\r$\n  • 清理程序文件、开始菜单快捷方式与注册表残留$\r$\n$\r$\n点击「下一步」立即开始卸载。"
LangString UNINST_FINISHTITLE ${LANG_SIMPCHINESE} "Like_En 已彻底卸载"
LangString UNINST_FINISHTEXT ${LANG_SIMPCHINESE} "Like_En 已完成安全清理，系统原有键盘与输入法已自动恢复。$\r$\n$\r$\n已完成清理：$\r$\n  • 已平滑移交系统默认输入法并注销 Like_En TSF/COM 注册$\r$\n  • 已停止后台服务（WeaselServer.exe）并清理开机自启项$\r$\n  • 已移除安装目录、用户自定义配置及全部注册表项"

!insertmacro MUI_LANGUAGE "English"
LangString DISPLAYNAME ${LANG_ENGLISH} "Like_En"
LangString LEGACY_DISPLAYNAME ${LANG_ENGLISH} "Bilingual-IME"
LangString UNINST_WELCOMETITLE ${LANG_ENGLISH} "Uninstall Like_En ${BIME_VERSION}"
LangString UNINST_WELCOMETEXT ${LANG_ENGLISH} "This wizard will safely and completely remove Like_En from your computer.$\r$\n$\r$\nSafe removal sequence:$\r$\n  • Smoothly hands off the active keyboard back to your system IME first$\r$\n  • Unregisters TSF/COM components and stops the background service$\r$\n  • Removes installation files, shortcuts, and registry entries$\r$\n$\r$\nClick Next to begin uninstalling."
LangString UNINST_FINISHTITLE ${LANG_ENGLISH} "Like_En Uninstalled"
LangString UNINST_FINISHTEXT ${LANG_ENGLISH} "Like_En has been cleanly removed and your system input method has been restored.$\r$\n$\r$\nCleaned up:$\r$\n  • Safe TSF profile handoff and COM/TSF unregistration$\r$\n  • Background service (WeaselServer.exe) and startup entry$\r$\n  • Program directory, Start Menu shortcuts, and registry keys"

;--------------------------------

Section "Uninstall Like_En"
  SectionIn RO

  ; 1. Locate WeaselRoot (supports both Like_En and legacy BilingualIME paths)
  ReadRegStr $R1 HKLM "Software\Rime\Weasel" "WeaselRoot"
  StrCmp $R1 "" 0 have_root
  ReadRegStr $R1 HKLM "${REG_UNINST_KEY}" "InstallLocation"
  StrCmp $R1 "" 0 have_root
  ReadRegStr $R1 HKLM "${LEGACY_BIME_UNINST_KEY}" "InstallLocation"
  StrCmp $R1 "" 0 have_root
  ReadRegStr $R0 HKLM "Software\Rime\Weasel" "InstallDir"
  StrCmp $R0 "" check_default_root
  IfFileExists "$R0\weasel-${BIME_VERSION}\*.*" 0 check_default_root
  StrCpy $R1 "$R0\weasel-${BIME_VERSION}"
  Goto have_root

check_default_root:
  IfFileExists "D:\Program Files\Like_En\weasel-${BIME_VERSION}\*.*" 0 check_pf64_like_en
  StrCpy $R1 "D:\Program Files\Like_En\weasel-${BIME_VERSION}"
  Goto have_root

check_pf64_like_en:
  IfFileExists "$PROGRAMFILES64\Like_En\weasel-${BIME_VERSION}\*.*" 0 check_legacy_d
  StrCpy $R1 "$PROGRAMFILES64\Like_En\weasel-${BIME_VERSION}"
  Goto have_root

check_legacy_d:
  IfFileExists "D:\Program Files\BilingualIME\weasel-${BIME_VERSION}\*.*" 0 check_legacy_pf64
  StrCpy $R1 "D:\Program Files\BilingualIME\weasel-${BIME_VERSION}"
  Goto have_root

check_legacy_pf64:
  IfFileExists "$PROGRAMFILES64\BilingualIME\weasel-${BIME_VERSION}\*.*" 0 no_root
  StrCpy $R1 "$PROGRAMFILES64\BilingualIME\weasel-${BIME_VERSION}"

have_root:
  ; If installed uninstaller exists, run it ONCE (avoid double WeaselSetup /u invocation)
  IfFileExists "$R1\uninstall.exe" 0 manual_tsf_unreg
  DetailPrint "Running installed Like_En uninstaller..."
  ExecWait '"$R1\uninstall.exe" /S _?=$R1'
  Goto remove_install_files

manual_tsf_unreg:
  ; Switch away from Like_En TSF profile & unregister BEFORE stopping WeaselServer.exe
  IfFileExists "$R1\WeaselSetup.exe" 0 stop_server
  DetailPrint "Switching active IME & unregistering TSF/COM..."
  ExecWait '"$R1\WeaselSetup.exe" /u'

stop_server:
  IfFileExists "$R1\WeaselServer.exe" 0 remove_install_files
  DetailPrint "Stopping WeaselServer.exe..."
  ExecWait '"$R1\WeaselServer.exe" /q'

remove_install_files:
  SetOutPath "$TEMP"
  RMDir /r "$R1\assets"
  RMDir /r "$R1\data"
  Delete "$R1\*.*"
  RMDir "$R1"

  Push $R1
  Call GetParentDir
  Pop $R2
  StrCmp $R2 "" +2
  RMDir "$R2"

no_root:
  ; 2. Clean active UserDir custom configs and HKCU\Software\Rime
  SetShellVarContext current
  ReadRegStr $R3 HKCU "Software\Rime\Weasel" "RimeUserDir"
  StrCmp $R3 "" 0 +2
  StrCpy $R3 "$APPDATA\Rime"
  Delete "$R3\default.custom.yaml"
  Delete "$R3\weasel.custom.yaml"
  Delete "$R3\luna_pinyin.custom.yaml"
  Delete "$R3\luna_pinyin_simp.custom.yaml"
  RMDir /r "$R3\build"
  RMDir "$R3"
  DeleteRegKey HKCU "Software\Rime"

  ; 3. Clean HKLM registry keys and Start Menu shortcuts (Like_En + legacy BilingualIME)
  DeleteRegKey HKLM "SOFTWARE\Rime"
  DeleteRegKey HKLM "${REG_UNINST_KEY}"
  DeleteRegKey HKLM "${LEGACY_BIME_UNINST_KEY}"
  DeleteRegKey HKLM "${LEGACY_WEASEL_UNINST_KEY}"
  SetRegView 64
  DeleteRegValue HKLM "Software\Microsoft\Windows\CurrentVersion\Run" "WeaselServer"
  SetRegView 32

  SetShellVarContext all
  Delete "$SMPROGRAMS\$(DISPLAYNAME)\*.*"
  RMDir "$SMPROGRAMS\$(DISPLAYNAME)"
  Delete "$SMPROGRAMS\$(LEGACY_DISPLAYNAME)\*.*"
  RMDir "$SMPROGRAMS\$(LEGACY_DISPLAYNAME)"
SectionEnd

Function GetParentDir
  Exch $R0
  Push $R1
  Push $R2
  Push $R3
  StrCpy $R1 0
  StrLen $R2 $R0
loop:
  IntOp $R1 $R1 + 1
  IntCmp $R1 $R2 none 0 none
  StrCpy $R3 $R0 1 -$R1
  StrCmp $R3 "\" found
  Goto loop
found:
  IntOp $R2 $R2 - $R1
  StrCpy $R0 $R0 $R2
  Goto done
none:
  StrCpy $R0 ""
done:
  Pop $R3
  Pop $R2
  Pop $R1
  Exch $R0
FunctionEnd
