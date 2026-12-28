; Plain Player: per-user setup. No admin rights.
Unicode true
!include LogicLib.nsh
!define NAME "Plain Player"
!define EXE  "PlainPlayer.exe"
!define ID   "PlainPlayer.Video"
!define UN   "Software\Microsoft\Windows\CurrentVersion\Uninstall\PlainPlayer"
!ifndef ENGINE
  !define ENGINE "engine"
!endif
!ifndef APP
  !define APP "app"
!endif
!ifndef OUT
  !define OUT "Plain Player Setup.exe"
!endif

Name "${NAME}"
OutFile "${OUT}"
InstallDir "$LOCALAPPDATA\Programs\Plain Player"
RequestExecutionLevel user
SetCompressor /SOLID lzma
SetCompressorDictSize 64
AutoCloseWindow true
BrandingText " "
ShowInstDetails nevershow
ShowUninstDetails nevershow
Icon plainplayer.ico
UninstallIcon plainplayer.ico
Page instfiles
UninstPage instfiles

!macro EachType DO
  !insertmacro ${DO} mp4
  !insertmacro ${DO} m4v
  !insertmacro ${DO} mov
  !insertmacro ${DO} mkv
  !insertmacro ${DO} webm
  !insertmacro ${DO} avi
  !insertmacro ${DO} wmv
  !insertmacro ${DO} mpg
  !insertmacro ${DO} mpeg
  !insertmacro ${DO} m2ts
  !insertmacro ${DO} mts
  !insertmacro ${DO} vob
  !insertmacro ${DO} flv
  !insertmacro ${DO} 3gp
  !insertmacro ${DO} ogv
!macroend
!macro AddType E
  WriteRegStr HKCU "Software\Classes\.${E}\OpenWithProgids" "${ID}" ""
  WriteRegStr HKCU "Software\Classes\Applications\${EXE}\SupportedTypes" ".${E}" ""
  WriteRegStr HKCU "Software\PlainPlayer\Capabilities\FileAssociations" ".${E}" "${ID}"
!macroend
!macro DelType E
  DeleteRegValue HKCU "Software\Classes\.${E}\OpenWithProgids" "${ID}"
!macroend

Var Update

Function .onInit
  ${If} ${FileExists} "$INSTDIR\${EXE}"
    StrCpy $Update 1
  ${EndIf}
FunctionEnd

Section
  again:
  Delete "$INSTDIR\${EXE}"
  ${If} ${FileExists} "$INSTDIR\${EXE}"
    MessageBox MB_RETRYCANCEL "Close Plain Player, then press Retry." /SD IDCANCEL IDRETRY again
    Abort
  ${EndIf}
  ; Version 1.0 kept its settings here
  RMDir /r "$INSTDIR\portable_config"

  SetOutPath "$INSTDIR"
  File "${APP}/${EXE}"
  File "${ENGINE}/libmpv-2.dll"
  File "${D3D}"
  File LICENSE.txt
  CreateShortcut "$SMPROGRAMS\Plain Player.lnk" "$INSTDIR\${EXE}"
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  ; What a video opens with
  WriteRegStr HKCU "Software\Classes\${ID}" "" "Video"
  WriteRegStr HKCU "Software\Classes\${ID}\DefaultIcon" "" "$INSTDIR\${EXE},0"
  WriteRegStr HKCU "Software\Classes\${ID}\shell\open" "FriendlyAppName" "${NAME}"
  WriteRegStr HKCU "Software\Classes\${ID}\shell\open\command" "" '"$INSTDIR\${EXE}" -- "%1"'
  WriteRegStr HKCU "Software\Classes\Applications\${EXE}" "FriendlyAppName" "${NAME}"
  WriteRegStr HKCU "Software\Classes\Applications\${EXE}\shell\open" "FriendlyAppName" "${NAME}"
  WriteRegStr HKCU "Software\Classes\Applications\${EXE}\shell\open\command" "" '"$INSTDIR\${EXE}" -- "%1"'

  ; The entry in Windows' own list of default apps
  WriteRegStr HKCU "Software\PlainPlayer\Capabilities" "ApplicationName" "${NAME}"
  WriteRegStr HKCU "Software\PlainPlayer\Capabilities" "ApplicationDescription" "Plays a video or a song. Nothing else."
  WriteRegStr HKCU "Software\PlainPlayer\Capabilities" "ApplicationIcon" "$INSTDIR\${EXE},0"
  WriteRegStr HKCU "Software\RegisteredApplications" "${NAME}" "Software\PlainPlayer\Capabilities"
  !insertmacro EachType AddType

  ; The entry in Settings > Apps, for removing it
  WriteRegStr HKCU "${UN}" "DisplayName" "${NAME}"
  WriteRegStr HKCU "${UN}" "DisplayIcon" "$INSTDIR\${EXE},0"
  WriteRegStr HKCU "${UN}" "DisplayVersion" "1.4"
  WriteRegStr HKCU "${UN}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UN}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UN}" "EstimatedSize" 120000
  WriteRegDWORD HKCU "${UN}" "NoModify" 1
  WriteRegDWORD HKCU "${UN}" "NoRepair" 1

  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd

Function .onInstSuccess
  ${If} $Update == 1
    MessageBox MB_OK "Plain Player 1.4 is in.$\r$\n$\r$\nYour videos and songs open with it as before." /SD IDOK
    Return
  ${EndIf}
  MessageBox MB_OK "Plain Player is in.$\r$\n$\r$\nRight-click a video, choose Open with, then Choose another app.$\r$\nPick Plain Player and press Always.$\r$\n$\r$\nDo that once for each kind of video, like mp4 or mov." /SD IDOK
FunctionEnd

Section Uninstall
  Delete "$INSTDIR\${EXE}"
  ${If} ${FileExists} "$INSTDIR\${EXE}"
    MessageBox MB_OK "Close the video that is playing, then remove Plain Player again." /SD IDOK
    Abort
  ${EndIf}
  !insertmacro EachType DelType
  DeleteRegKey HKCU "Software\Classes\${ID}"
  DeleteRegKey HKCU "Software\Classes\Applications\${EXE}"
  DeleteRegKey HKCU "Software\PlainPlayer"
  DeleteRegValue HKCU "Software\RegisteredApplications" "${NAME}"
  DeleteRegKey HKCU "${UN}"
  Delete "$INSTDIR\d3dcompiler_43.dll"
  Delete "$INSTDIR\LICENSE.txt"
  Delete "$INSTDIR\Uninstall.exe"
  Delete "$INSTDIR\libmpv-2.dll"
  Delete "$SMPROGRAMS\Plain Player.lnk"
  ; The list in %APPDATA%\Plain Player stays: it is the user's own.
  RMDir "$INSTDIR"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd
