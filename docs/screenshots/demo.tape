# VHS recording script for the README demo GIF (VHS 2.x syntax).
#
#   1. Build the fixture:  docs/screenshots/make-fixture.sh
#   2. Record the GIF:     vhs docs/screenshots/demo.tape
#
# Scenes (~13s): launch + history, commit inspector, side-by-side,
# syntax-highlight toggle.

Output docs/screenshots/prettygit-demo.gif
Set Shell bash
Set FontSize 20
Set Columns 120
Set Rows 34
Set Framerate 12
Set Padding 48
Set TypingSpeed 55ms

Hide
  Type `export PS1='$ ' PATH="$PWD:$PATH" && cd docs/screenshots/demo-repo && clear`
  Enter
  Sleep 600ms
Show

# Scene 1 — launch and history (~3s)
Sleep 400ms
Type "prettygit"
Enter
Sleep 1000ms
Down
Sleep 600ms

# Scene 2 — open a commit and inspect the changes (~4s)
Enter
Sleep 1200ms
Space
Sleep 300ms
Space
Sleep 800ms

# Scene 3 — switch to side-by-side (~3s)
Type "s"
Sleep 2500ms

# Scene 4 — syntax highlighting on/off (~3s)
Type "h"
Sleep 1100ms
Type "H"
Sleep 1800ms

# Quit hidden, so the GIF ends on the highlighted side-by-side view
Hide
  Type "q"
  Sleep 400ms
