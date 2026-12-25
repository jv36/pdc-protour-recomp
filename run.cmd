@echo off
rem Launch the Release build with keyboard-as-gamepad enabled.
cd /d "%~dp0"
"%~dp0out\build\win-amd64\Release\pdc_protour.exe" --title.game_root=assets --hid.mnk_mode=true %*
