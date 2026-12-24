; Like_En NSIS Installer Script
; Light Futuristic UI + Offline Neural Companion IME (Weasel + CTranslate2 CPU INT8)
; Outputs directly to D:\bilingual-ime\releases\v0.3.0\Like_En-0.3.0-setup.exe

!include FileFunc.nsh
!include LogicLib.nsh
!include MUI2.nsh
!include x64.nsh
!include winVer.nsh

Unicode true

!ifndef BIME_VERSION
!define BIME_VERSION "0.3.0"
!endif

!ifndef BIME_BUILD
!define BIME_BUILD "0"
!endif

!ifndef STAGE_DIR
!define STAGE_DIR "..\..\out\release-stage"
!endif

!ifndef OUT_FILE
!ifdef OUT_EXE
!define OUT_FILE "${OUT_EXE}"
!else
!define OUT_FILE "..\..\releases\v${BIME_VERSION}\Like_En-${BIME_VERSION}-setup.exe"
!endif
!endif

!define WEASEL_ROOT "$INSTDIR\weasel-${BIME_VERSION}"
!define REG_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Like_En"
!define LEGACY_BIME_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BilingualIME"
!define LEGACY_WEASEL_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Weasel"

Name "Like_En ${BIME_VERSION}"
BrandingText "Like_En ${BIME_VERSION}"
UninstallCaption "$(UNINST_CAPTION)"
OutFile "${OUT_FILE}"

VIProductVersion "${BIME_VERSION}.${BIME_BUILD}"
VIAddVersionKey /LANG=2052 "ProductName" "Like_En"
VIAddVersionKey /LANG=2052 "Comments" "Like_En Offline Bilingual Companion IME (CPU INT8)"
VIAddVersionKey /LANG=2052 "CompanyName" "Like_En"
VIAddVersionKey /LANG=2052 "LegalCopyright" "GPL-3.0 / CC-BY-4.0 / Apache-2.0 / CC-BY-SA-4.0"
VIAddVersionKey /LANG=2052 "FileDescription" "Like_En Setup"
VIAddVersionKey /LANG=2052 "FileVersion" "${BIME_VERSION}"

;--------------------------------
; Light Futuristic MUI2 Visual Theme

!define MUI_ICON "..\third_party\weasel\resource\weasel.ico"
!define MUI_UNICON "..\third_party\weasel\resource\weasel.ico"

!define MUI_BGCOLOR "F5F9FF"
!define MUI_TEXTCOLOR "0F172A"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "assets\like_en_install_header.bmp"
!define MUI_HEADERIMAGE_UNBITMAP "assets\like_en_uninstall_header.bmp"
!define MUI_HEADER_TRANSPARENT_TEXT

!define MUI_WELCOMEFINISHPAGE_BITMAP "assets\like_en_install_sidebar.bmp"
!define MUI_UNWELCOMEFINISHPAGE_BITMAP "assets\like_en_uninstall_sidebar.bmp"

!ifdef USE_ZLIB
SetCompressor zlib
!else
SetCompressor /SOLID lzma
!endif

RequestExecutionLevel admin

;--------------------------------
; Pages

!define MUI_WELCOMEPAGE_TITLE_3LINES
!define MUI_WELCOMEPAGE_TITLE "$(WELCOMETITLE)"
!define MUI_WELCOMEPAGE_TEXT "$(WELCOMETEXT)"
!insertmacro MUI_PAGE_WELCOME

!insertmacro MUI_PAGE_LICENSE "${STAGE_DIR}\LICENSE.txt"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES

!define MUI_FINISHPAGE_TITLE_3LINES
!define MUI_FINISHPAGE_TITLE "$(FINISHTITLE)"
!define MUI_FINISHPAGE_TEXT "$(FINISHTEXT)"
!define MUI_FINISHPAGE_RUN "$INSTDIR\WeaselSetup.exe"
!define MUI_FINISHPAGE_RUN_PARAMETERS "/settings"
!define MUI_FINISHPAGE_RUN_TEXT "$(FINISHRUN_SETTINGS)"
!insertmacro MUI_PAGE_FINISH

!define MUI_WELCOMEPAGE_TITLE_3LINES
!define MUI_WELCOMEPAGE_TITLE "$(UNINST_WELCOMETITLE)"
!define MUI_WELCOMEPAGE_TEXT "$(UNINST_WELCOMETEXT)"
!insertmacro MUI_UNPAGE_WELCOME

!insertmacro MUI_UNPAGE_INSTFILES

!define MUI_FINISHPAGE_NOREBOOTSUPPORT
!define MUI_FINISHPAGE_TITLE_3LINES
!define MUI_FINISHPAGE_TITLE "$(UNINST_FINISHTITLE)"
!define MUI_FINISHPAGE_TEXT "$(UNINST_FINISHTEXT)"
!insertmacro MUI_UNPAGE_FINISH

;--------------------------------
; Languages

!insertmacro MUI_LANGUAGE "SimpChinese"
SetFont /LANG=${LANG_SIMPCHINESE} "Microsoft YaHei UI" 9
LangString DISPLAYNAME ${LANG_SIMPCHINESE} "Like_En 智能双语输入法"
LangString LEGACY_DISPLAYNAME ${LANG_SIMPCHINESE} "Bilingual-IME 双语伴随输入法"
LangString LNKFORBIME_SETTINGS ${LANG_SIMPCHINESE} "Like_En 设置与使用指南"
LangString LNKFORDEPLOY ${LANG_SIMPCHINESE} "Like_En 重新部署"
LangString LNKFORSERVER ${LANG_SIMPCHINESE} "Like_En 后台服务"
LangString LNKFORUSERFOLDER ${LANG_SIMPCHINESE} "Like_En 用户配置目录"
LangString LNKFORAPPFOLDER ${LANG_SIMPCHINESE} "Like_En 程序目录"
LangString LNKFORUNINSTALL ${LANG_SIMPCHINESE} "卸载 Like_En"
LangString CONFIRMATION ${LANG_SIMPCHINESE} '检测到旧版本输入法，安装 Like_En 前将自动平滑卸载旧版。$\n$\n点击 "确定" 继续升级，或点击 "取消" 退出。'
LangString SYSTEMVERSIONNOTOK ${LANG_SIMPCHINESE} "您的系统不被支持，最低系统要求: Windows 8.1 x64!"
LangString X64REQUIRED ${LANG_SIMPCHINESE} "Like_En 需要 64 位 Windows 系统。"
LangString WELCOMETITLE ${LANG_SIMPCHINESE} "欢迎安装 Like_En ${BIME_VERSION}"
LangString WELCOMETEXT ${LANG_SIMPCHINESE} "Like_En 是一款纯本地离线运行的智能双语伴随拼音输入法。$\r$\n$\r$\n核心体验：$\r$\n  • 浅色未来感横排双行候选框，每行容纳 7 个词，译文无括号对齐$\r$\n  • ← / → 左右选词，↑ / ↓ 上下选拼音光标，支持拼音纠错容错$\r$\n  • Space 上屏中文，Shift + Space / Shift + 1~7 直出外文译文$\r$\n  • 内置 EN / JA / KO / FR 四语离线词库 + 英语离线长句翻译，日/韩/法长句包可在设置中按需下载$\r$\n$\r$\n点击「下一步」开始安装。"
LangString FINISHTITLE ${LANG_SIMPCHINESE} "Like_En 安装就绪"
LangString FINISHTEXT ${LANG_SIMPCHINESE} "已自动配置「简体拼音 · 浅色未来感 · 每行 7 词」并启动后台服务。$\r$\n$\r$\n快捷上手：$\r$\n  • ← / → 选词  |  ↑ / ↓ 选拼音  |  Space 中文  |  Shift+Space 译文$\r$\n  • Shift+1~7 选词直译  |  Ctrl+Shift+L 切换 EN/JA/KO/FR/OFF$\r$\n  • 按 Win+Space 切换至 Like_En 即可输入（升级覆盖后重启已开应用即生效）"
LangString FINISHRUN_SETTINGS ${LANG_SIMPCHINESE} "打开 Like_En 双语设置与键位指南"
LangString UNINST_CAPTION ${LANG_SIMPCHINESE} "卸载 Like_En ${BIME_VERSION}"
LangString UNINST_WELCOMETITLE ${LANG_SIMPCHINESE} "卸载 Like_En ${BIME_VERSION}"
LangString UNINST_WELCOMETEXT ${LANG_SIMPCHINESE} "本向导将安全、彻底地移除 Like_En 智能双语输入法。$\r$\n$\r$\n卸载前会自动执行以下保护：$\r$\n  • 平滑切回系统原有输入法，避免任务栏图标消失或卡顿$\r$\n  • 注销输入法 COM/TSF 服务并停止后台翻译进程$\r$\n  • 清理程序文件、开始菜单快捷方式与注册表残留$\r$\n$\r$\n点击「卸载」立即开始安全卸载。"
LangString UNINST_FINISHTITLE ${LANG_SIMPCHINESE} "Like_En 已彻底卸载"
LangString UNINST_FINISHTEXT ${LANG_SIMPCHINESE} "Like_En 已完成安全清理，系统原有键盘与输入法已自动恢复。$\r$\n$\r$\n已完成清理：$\r$\n  • 已平滑移交系统默认输入法并注销 Like_En TSF/COM 注册$\r$\n  • 已停止后台服务（WeaselServer.exe）并清理开机自启项$\r$\n  • 已移除安装目录、用户自定义配置及全部注册表项"

!insertmacro MUI_LANGUAGE "English"
SetFont /LANG=${LANG_ENGLISH} "Segoe UI" 9
LangString DISPLAYNAME ${LANG_ENGLISH} "Like_En"
LangString LEGACY_DISPLAYNAME ${LANG_ENGLISH} "Bilingual-IME"
LangString LNKFORBIME_SETTINGS ${LANG_ENGLISH} "Like_En Settings & Guide"
LangString LNKFORDEPLOY ${LANG_ENGLISH} "Like_En Deploy"
LangString LNKFORSERVER ${LANG_ENGLISH} "Like_En Background Service"
LangString LNKFORUSERFOLDER ${LANG_ENGLISH} "Like_En User Folder"
LangString LNKFORAPPFOLDER ${LANG_ENGLISH} "Like_En App Folder"
LangString LNKFORUNINSTALL ${LANG_ENGLISH} "Uninstall Like_En"
LangString CONFIRMATION ${LANG_ENGLISH} "A previous version was detected and will be removed cleanly before installing Like_En.$\n$\nPress 'OK' to continue, or 'Cancel' to exit."
LangString SYSTEMVERSIONNOTOK ${LANG_ENGLISH} "Your Windows version is not supported. Minimum required: Windows 8.1 x64!"
LangString X64REQUIRED ${LANG_ENGLISH} "Like_En requires a 64-bit Windows operating system."
LangString WELCOMETITLE ${LANG_ENGLISH} "Welcome to Like_En ${BIME_VERSION}"
LangString WELCOMETEXT ${LANG_ENGLISH} "Like_En is a 100% offline neural bilingual Pinyin input method.$\r$\n$\r$\nHighlights:$\r$\n  • Light Futuristic horizontal 2-row bar (7 candidates per row)$\r$\n  • Left/Right select word | Up/Down navigate Pinyin | Typo correction$\r$\n  • Space commits Chinese | Shift+Space or Shift+1~7 commits translation$\r$\n  • Built-in EN / JA / KO / FR offline dicts + EN neural model (JA/KO/FR packs on demand)$\r$\n$\r$\nClick Next to begin installation."
LangString FINISHTITLE ${LANG_ENGLISH} "Like_En is Ready"
LangString FINISHTEXT ${LANG_ENGLISH} "Deployed Simplified Pinyin (7-word Light Futuristic theme) and started the service.$\r$\n$\r$\nQuick Guide:$\r$\n  • Left/Right: Select word | Up/Down: Move Pinyin | Shift+Space: Translate$\r$\n  • Shift+1~7: Direct N-th translation | Ctrl+Shift+L: Cycle EN/JA/KO/FR/OFF$\r$\n  • Press Win+Space to switch to Like_En and start typing."
LangString FINISHRUN_SETTINGS ${LANG_ENGLISH} "Open Like_En Settings & Quick Guide"
LangString UNINST_CAPTION ${LANG_ENGLISH} "Uninstall Like_En ${BIME_VERSION}"
LangString UNINST_WELCOMETITLE ${LANG_ENGLISH} "Uninstall Like_En ${BIME_VERSION}"
LangString UNINST_WELCOMETEXT ${LANG_ENGLISH} "This wizard will safely and completely remove Like_En from your computer.$\r$\n$\r$\nSafe removal sequence:$\r$\n  • Smoothly hands off the active keyboard back to your system IME first$\r$\n  • Unregisters TSF/COM components and stops the background service$\r$\n  • Removes installation files, shortcuts, and registry entries$\r$\n$\r$\nClick Uninstall to begin removing Like_En."
LangString UNINST_FINISHTITLE ${LANG_ENGLISH} "Like_En Uninstalled"
LangString UNINST_FINISHTEXT ${LANG_ENGLISH} "Like_En has been cleanly removed and your system input method has been restored.$\r$\n$\r$\nCleaned up:$\r$\n  • Safe TSF profile handoff and COM/TSF unregistration$\r$\n  • Background service (WeaselServer.exe) and startup entry$\r$\n  • Program directory, Start Menu shortcuts, and registry keys"

;--------------------------------

Function .onInit
  ${IfNot} ${AtLeastWin8.1}
    IfSilent toquit
    MessageBox MB_OK "$(SYSTEMVERSIONNOTOK)"
toquit:
    Quit
  ${EndIf}

  ${IfNot} ${RunningX64}
    IfSilent toquit_arch
    MessageBox MB_OK "$(X64REQUIRED)"
toquit_arch:
    Quit
  ${EndIf}

  StrCmp $INSTDIR "" 0 instdir_ready
  ReadRegStr $R0 HKLM "Software\Rime\Weasel" "InstallDir"
  StrCmp $R0 "" 0 use_reg_instdir
  IfFileExists "D:\*" 0 use_progfiles64
  StrCpy $INSTDIR "D:\Program Files\Like_En"
  Goto instdir_ready
use_progfiles64:
  StrCpy $INSTDIR "$PROGRAMFILES64\Like_En"
  Goto instdir_ready
use_reg_instdir:
  StrCpy $INSTDIR "$R0"
instdir_ready:

  ReadRegStr $R0 HKLM "${REG_UNINST_KEY}" "UninstallString"
  StrCmp $R0 "" check_legacy_bime
  Goto confirm_upgrade

check_legacy_bime:
  ReadRegStr $R0 HKLM "${LEGACY_BIME_UNINST_KEY}" "UninstallString"
  StrCmp $R0 "" check_legacy_weasel
  Goto confirm_upgrade

check_legacy_weasel:
  ReadRegStr $R0 HKLM "${LEGACY_WEASEL_UNINST_KEY}" "UninstallString"
  StrCmp $R0 "" done

confirm_upgrade:
  StrCpy $0 "Upgrade"
  IfSilent uninst 0
  MessageBox MB_OKCANCEL|MB_ICONINFORMATION "$(CONFIRMATION)" IDOK uninst
  Abort

uninst:
  ReadRegStr $R1 HKLM SOFTWARE\Rime\Weasel "WeaselRoot"
  StrCmp $R1 "" clean_reg
  IfFileExists "$R1\WeaselServer.exe" 0 clean_reg
  ExecWait '"$R1\WeaselServer.exe" /q'

clean_reg:
  DeleteRegKey HKLM SOFTWARE\Rime
  DeleteRegKey HKLM "${REG_UNINST_KEY}"
  DeleteRegKey HKLM "${LEGACY_BIME_UNINST_KEY}"
  DeleteRegKey HKLM "${LEGACY_WEASEL_UNINST_KEY}"
  SetRegView 64
  DeleteRegValue HKLM "Software\Microsoft\Windows\CurrentVersion\Run" "WeaselServer"
  SetRegView 32
  StrCmp $R1 "" skip_old_files
  RMDir /r "$R1\assets"
  RMDir /r "$R1\data"
  Delete "$R1\*.*"
  RMDir "$R1"
skip_old_files:
  SetShellVarContext all
  Delete "$SMPROGRAMS\$(DISPLAYNAME)\*.*"
  RMDir "$SMPROGRAMS\$(DISPLAYNAME)"
  Delete "$SMPROGRAMS\$(LEGACY_DISPLAYNAME)\*.*"
  RMDir "$SMPROGRAMS\$(LEGACY_DISPLAYNAME)"
  SetRebootFlag true
  Sleep 500

done:
FunctionEnd

InstallDirRegKey HKLM "Software\Rime\Weasel" "InstallDir"

Section "Like_En Core & Input Method"
  SectionIn RO

  WriteRegStr HKLM SOFTWARE\Rime\Weasel "InstallDir" "$INSTDIR"
  StrCpy $INSTDIR "${WEASEL_ROOT}"

  ${If} $0 != "Upgrade"
    IfFileExists "$INSTDIR\WeaselServer.exe" 0 +2
    ExecWait '"$INSTDIR\WeaselServer.exe" /q'
  ${EndIf}

  SetOverwrite on
  SetOutPath "$INSTDIR"

  ; Upstream Weasel /MT binaries (x86+x64 TSF, x64 Server/Deployer, x86 Setup)
  File "${STAGE_DIR}\LICENSE.txt"
  File "${STAGE_DIR}\README.txt"
  File "${STAGE_DIR}\weasel.dll"
  File "${STAGE_DIR}\weaselx64.dll"
  File "${STAGE_DIR}\WeaselDeployer.exe"
  File "${STAGE_DIR}\WeaselServer.exe"
  File "${STAGE_DIR}\WeaselSetup.exe"
  File "${STAGE_DIR}\WeaselLanguageProfile.ps1"
  File "${STAGE_DIR}\start_service.bat"
  File "${STAGE_DIR}\stop_service.bat"
  File "${STAGE_DIR}\rime.dll"
  File "${STAGE_DIR}\weasel.ico"
  File "${STAGE_DIR}\zh.ico"
  File "${STAGE_DIR}\en.ico"

  ; Like_En translation core (/MD, CPU INT8) & runtime DLLs
  File "${STAGE_DIR}\translator_core.dll"
  File "${STAGE_DIR}\ctranslate2.dll"
  File "${STAGE_DIR}\dnnl.dll"
  File "${STAGE_DIR}\libprotobuf-lite.dll"
  File "${STAGE_DIR}\abseil_dll.dll"
  File "${STAGE_DIR}\spdlog.dll"
  File "${STAGE_DIR}\fmt.dll"

  ; Shared Rime schemas, modern Simplified dicts (Rime Ice), Qwen Octagram model & opencc + Like_En overrides
  SetOutPath "$INSTDIR\data"
  File "${STAGE_DIR}\data\*.yaml"
  File /nonfatal "${STAGE_DIR}\data\*.txt"
  File "${STAGE_DIR}\data\*.gram"

  SetOutPath "$INSTDIR\data\cn_dicts"
  File "${STAGE_DIR}\data\cn_dicts\*.dict.yaml"

  SetOutPath "$INSTDIR\data\opencc"
  File "${STAGE_DIR}\data\opencc\*.json"
  File "${STAGE_DIR}\data\opencc\*.ocd*"

  ; Like_En offline assets (config, 4x SQLite dicts, manifest, models)
  SetOutPath "$INSTDIR\assets\config"
  File "${STAGE_DIR}\assets\config\bilingual.yaml"

  SetOutPath "$INSTDIR\assets\rime"
  File "${STAGE_DIR}\assets\rime\*.yaml"

  SetOutPath "$INSTDIR\assets\dicts"
  File "${STAGE_DIR}\assets\dicts\dict_en.db"
  File "${STAGE_DIR}\assets\dicts\dict_ja.db"
  File "${STAGE_DIR}\assets\dicts\dict_ko.db"
  File "${STAGE_DIR}\assets\dicts\dict_fr.db"

  SetOutPath "$INSTDIR\assets\models"
  File "${STAGE_DIR}\assets\models\manifest.json"
!ifndef NO_MODELS
!if /FileExists "${STAGE_DIR}\assets\models\opus-mt-zh-en-int8\model.bin"
  SetOutPath "$INSTDIR\assets\models\opus-mt-zh-en-int8"
  File "${STAGE_DIR}\assets\models\opus-mt-zh-en-int8\*.*"
!endif
!if /FileExists "${STAGE_DIR}\assets\models\opus-mt-tc-big-zh-ja-int8\model.bin"
  SetOutPath "$INSTDIR\assets\models\opus-mt-tc-big-zh-ja-int8"
  File "${STAGE_DIR}\assets\models\opus-mt-tc-big-zh-ja-int8\*.*"
!endif
!if /FileExists "${STAGE_DIR}\assets\models\opus-mt-en-fr-int8\model.bin"
  SetOutPath "$INSTDIR\assets\models\opus-mt-en-fr-int8"
  File "${STAGE_DIR}\assets\models\opus-mt-en-fr-int8\*.*"
!endif
!if /FileExists "${STAGE_DIR}\assets\models\opus-mt-tc-big-en-ko-int8\model.bin"
  SetOutPath "$INSTDIR\assets\models\opus-mt-tc-big-en-ko-int8"
  File "${STAGE_DIR}\assets\models\opus-mt-tc-big-en-ko-int8\*.*"
!endif
!endif

  SetOutPath "$INSTDIR"

  ; Persist WeaselRoot BEFORE WeaselSetup registers TSF so RegisterProfiles()
  ; points IconFile to the versioned <WeaselRoot>\weasel.ico path.
  WriteRegStr HKLM SOFTWARE\Rime\Weasel "WeaselRoot" "$INSTDIR"

  ; Register x86 + x64 TSF COM & Like_En IME profile silently
  StrCpy $R2 "/s"
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/T" $R1
  IfErrors +2 0
  StrCpy $R2 "/t"

  ExecWait '"$INSTDIR\WeaselSetup.exe" $R2'

  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayName" "$(DISPLAYNAME)"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayIcon" '"$INSTDIR\WeaselServer.exe"'
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayVersion" "${BIME_VERSION}.${BIME_BUILD}"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKLM "${REG_UNINST_KEY}" "Publisher" "Like_En"
  WriteRegDWORD HKLM "${REG_UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${REG_UNINST_KEY}" "NoRepair" 1
  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; Resolve active RimeUserDir
  SetShellVarContext current
  ReadRegStr $R3 HKCU "Software\Rime\Weasel" "RimeUserDir"
  StrCmp $R3 "" 0 userdir_ready
  StrCpy $R3 "$APPDATA\Rime"
  WriteRegStr HKCU "Software\Rime\Weasel" "RimeUserDir" "$R3"
userdir_ready:
  CreateDirectory "$R3"

  ; Lossless UserDB upgrade preservation:
  ; NEVER delete $R3\*.userdb or $R3\like_en_user.userdb during installation/upgrade so
  ; the user's learned typing habits survive intact across versions.
  ; Only overwrite custom YAML overlays and clean compiled $R3\build\ cache artifacts.
  SetOverwrite on
  SetOutPath "$R3"
  File "${STAGE_DIR}\assets\rime\default.custom.yaml"
  File "${STAGE_DIR}\assets\rime\weasel.custom.yaml"
  File "${STAGE_DIR}\assets\rime\luna_pinyin.custom.yaml"
  File "${STAGE_DIR}\assets\rime\luna_pinyin_simp.custom.yaml"

  ; Remove stale legacy schema & pre-upgrade lexicon build artifacts so deploy rebuilds cleanly
  ; (never touches *.userdb folders in $R3)
  Delete "$R3\build\bopomofo*"
  Delete "$R3\build\cangjie5*"
  Delete "$R3\build\quick5*"
  Delete "$R3\build\stroke*"
  Delete "$R3\build\terra_pinyin*"
  Delete "$R3\build\luna_pinyin*"
  Delete "$R3\build\like_en_pinyin*"
  Delete "$R3\build\default.yaml"
  Delete "$R3\build\weasel.yaml"

  ; Silently deploy Rime schemas & custom configs
  SetOutPath "$INSTDIR"
  ExecWait '"$INSTDIR\WeaselDeployer.exe" /deploy'

  SetRegView 64
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Run" "WeaselServer" '"$INSTDIR\WeaselServer.exe"'
  SetRegView 32

  ; Enable Like_En automatic update notification check by default (preserve user choice if already set)
  ReadRegStr $R4 HKCU "Software\Rime\Weasel\Updates" "CheckForUpdates"
  StrCmp $R4 "" 0 +2
  WriteRegStr HKCU "Software\Rime\Weasel\Updates" "CheckForUpdates" "1"

  ; Start WeaselServer.exe safely at user level (de-elevated via shell token)
  ExecWait '"$INSTDIR\WeaselSetup.exe" /runserver'

  ; Flush Shell icon cache and safely refresh TextInputHost on upgrade so
  ; taskbar / language bar icons immediately pick up the new versioned .ico files
  ; without ever touching explorer.exe.
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
  StrCmp $0 "Upgrade" 0 skip_upgrade_icon_refresh
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /IM TextInputHost.exe'
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
  SetRebootFlag true
skip_upgrade_icon_refresh:
SectionEnd

Section "Start Menu Shortcuts"
  SetShellVarContext all
  CreateDirectory "$SMPROGRAMS\$(DISPLAYNAME)"
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORBIME_SETTINGS).lnk" "$INSTDIR\WeaselSetup.exe" "/settings" "$INSTDIR\WeaselSetup.exe" 0
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORDEPLOY).lnk" "$INSTDIR\WeaselDeployer.exe" "/deploy" "$SYSDIR\shell32.dll" 144
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORSERVER).lnk" "$INSTDIR\WeaselServer.exe" "" "$INSTDIR\WeaselServer.exe" 0
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORUSERFOLDER).lnk" "$INSTDIR\WeaselServer.exe" "/userdir" "$SYSDIR\shell32.dll" 126
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORAPPFOLDER).lnk" "$INSTDIR\WeaselServer.exe" "/weaseldir" "$SYSDIR\shell32.dll" 19
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORUNINSTALL).lnk" "$INSTDIR\uninstall.exe" "" "$INSTDIR\uninstall.exe" 0
SectionEnd

Section "Uninstall"
  ; 1. Switch active Windows TSF profile away & unregister cleanly BEFORE stopping WeaselServer
  ;    to prevent taskbar keyboard indicator freeze/disappearance.
  IfFileExists "$INSTDIR\WeaselSetup.exe" 0 stop_srv
  ExecWait '"$INSTDIR\WeaselSetup.exe" /u'

stop_srv:
  IfFileExists "$INSTDIR\WeaselServer.exe" 0 clean_userdir
  ExecWait '"$INSTDIR\WeaselServer.exe" /q'

clean_userdir:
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

  DeleteRegKey HKLM SOFTWARE\Rime
  DeleteRegKey HKLM "${REG_UNINST_KEY}"
  DeleteRegKey HKLM "${LEGACY_BIME_UNINST_KEY}"
  DeleteRegKey HKLM "${LEGACY_WEASEL_UNINST_KEY}"
  SetRegView 64
  DeleteRegValue HKLM "Software\Microsoft\Windows\CurrentVersion\Run" "WeaselServer"
  SetRegView 32

  SetOutPath "$TEMP"
  RMDir /r "$INSTDIR\assets"
  RMDir /r "$INSTDIR\data"
  Delete "$INSTDIR\*.*"
  RMDir "$INSTDIR"

  Push $INSTDIR
  Call un.GetParent
  Pop $R0
  StrCmp $R0 "" +2
  RMDir "$R0"

  SetShellVarContext all
  Delete "$SMPROGRAMS\$(DISPLAYNAME)\*.*"
  RMDir "$SMPROGRAMS\$(DISPLAYNAME)"
  Delete "$SMPROGRAMS\$(LEGACY_DISPLAYNAME)\*.*"
  RMDir "$SMPROGRAMS\$(LEGACY_DISPLAYNAME)"
SectionEnd

Function un.GetParent
  Exch $R0
  Push $R1
  Push $R2
  Push $R3
  StrCpy $R1 0
  StrLen $R2 $R0
loop:
  IntOp $R1 $R1 + 1
  IntCmp $R1 $R2 getparent_none 0 getparent_none
  StrCpy $R3 $R0 1 -$R1
  StrCmp $R3 "\" getparent_found
  Goto loop
getparent_found:
  IntOp $R2 $R2 - $R1
  StrCpy $R0 $R0 $R2
  Goto getparent_done
getparent_none:
  StrCpy $R0 ""
getparent_done:
  Pop $R3
  Pop $R2
  Pop $R1
  Exch $R0
FunctionEnd
