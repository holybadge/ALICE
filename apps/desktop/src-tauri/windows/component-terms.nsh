; Included before Tauri declares its pages and sections. /P can reach the
; maintenance page before the first section, so stop it at GUI startup too.
!define MUI_LICENSEPAGE_CHECKBOX
!define MUI_CUSTOMFUNCTION_GUIINIT AliceInteractiveOnly
Function AliceInteractiveOnly
  ${GetOptions} $CMDLINE "/P" $0
  IfErrors done
  SetErrorLevel 1639
  Quit
  done:
FunctionEnd

Section -AliceInteractiveOnly
  IfSilent reject
  ${GetOptions} $CMDLINE "/P" $0
  IfErrors done
  reject:
    SetErrorLevel 1639
    Quit
  done:
SectionEnd
