# README demo. From the project root, build prettygit, then run
#   docs/screenshots/make-fixture.sh
#   vhs docs/screenshots/demo.tape

Output docs/screenshots/prettygit-demo.gif
Set Shell bash
Set FontSize 20
Set Columns 96
Set Rows 17
Set Framerate 12
Set Theme "TokyoNight"
Set Padding 22
Set Margin 16
Set MarginFill "#415679"
Set BorderRadius 14
Set WindowBar Colorful
Set TypingSpeed 150ms

# Start and finish in the log so the loop stays in context.
Hide
  Type@1ms `cd docs/screenshots/demo-repo && LC_ALL=en_US.UTF-8 ../../../prettygit`
  Enter
  Sleep 800ms
Show
Sleep 1200ms

# Find the change to wind alerts.
Down
Down
Down
Sleep 700ms
PageDown
Sleep 700ms
PageUp
Sleep 700ms
Type@100ms "/summaries"
Sleep 800ms
Enter
Sleep 1500ms

# Scroll the Cape Town patch and browse the changed files.
Enter
Sleep 1800ms
Down
Down
Down
Down
Down
Down
Sleep 900ms
Tab
Sleep 500ms
PageDown
Sleep 1200ms
PageDown
Sleep 1200ms
PageUp
Sleep 500ms
PageUp
Sleep 1000ms

# Compare the patch side by side and return to history.
Type "s"
Sleep 1000ms
Type "t"
Sleep 2400ms
Escape
Sleep 1100ms
Escape
Sleep 400ms
PageUp
Sleep 400ms
Hide
  Type "q"
  Sleep 400ms
