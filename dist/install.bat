@echo off
setlocal
rem Fireteam installer. Run from the Fireteam folder inside the game folder.
cd /d "%~dp0.."
if not exist "zombies-arent-real.exe" (
  echo Could not find zombies-arent-real.exe. Put the Fireteam folder inside the game folder and run this again.
  pause & exit /b 1
)

rem Back up saves once, before anything else.
if not exist "steam_cloud_backup_fireteam" if not exist "steam_cloud_backup_zarmod" (
  echo Backing up steam_cloud to steam_cloud_backup_fireteam ...
  xcopy "steam_cloud" "steam_cloud_backup_fireteam\" /e /i /q /y >nul
)

rem Keep the real Steam DLL as steam_api64_o.dll (only the first time).
if not exist "steam_api64_o.dll" (
  ren "steam_api64.dll" "steam_api64_o.dll" || (echo Could not rename steam_api64.dll. Close the game and try again. & pause & exit /b 1)
)

copy /y "Fireteam\steam_api64.dll" "steam_api64.dll" >nul || (echo Could not copy the mod DLL. Close the game and try again. & pause & exit /b 1)
if not exist "fireteam.ini" if exist "zarmod.ini" ren "zarmod.ini" "fireteam.ini"
if not exist "fireteam_owners.txt" if exist "zarmod_owners.txt" ren "zarmod_owners.txt" "fireteam_owners.txt"
if not exist "fireteam.ini" copy /y "Fireteam\fireteam.ini" "fireteam.ini" >nul

echo Fireteam installed. Logs will appear in the logs folder as fireteam-*.txt.
pause
