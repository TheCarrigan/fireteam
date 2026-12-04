@echo off
setlocal
rem Fireteam uninstaller (works for every version, including zarmod, its name before 0.7).
rem Puts the original Steam DLL back and removes the files Fireteam created.
cd /d "%~dp0.."
if not exist "zombies-arent-real.exe" (
  echo Could not find zombies-arent-real.exe. Run this from the Fireteam folder inside the game folder.
  pause
  exit /b 1
)

echo This removes Fireteam from:
echo   %CD%
echo.

rem 1. Put the real Steam DLL back.
if exist "steam_api64_o.dll" (
  del /q "steam_api64.dll" 2>nul
  if exist "steam_api64.dll" (
    echo Could not remove the mod DLL. Close the game and try again.
    pause
    exit /b 1
  )
  ren "steam_api64_o.dll" "steam_api64.dll"
  if not exist "steam_api64.dll" (
    echo Could not put the original steam_api64.dll back. Use "Verify integrity of game files" in Steam.
    pause
    exit /b 1
  )
  echo Restored the original steam_api64.dll.
) else (
  echo The original steam_api64.dll is already in place.
)

rem 2. Settings and logs.
if exist "fireteam.ini" del /q "fireteam.ini" && echo Deleted fireteam.ini.
if exist "logs\fireteam-*.txt" del /q "logs\fireteam-*.txt" && echo Deleted the Fireteam logs. The game's own logs are kept.
if exist "fireteam-v*.zip" del /q "fireteam-v*.zip" && echo Deleted the Fireteam zip.
if exist "fireteam_owners.txt" del /q "fireteam_owners.txt" && echo Deleted fireteam_owners.txt.
rem Files from when the mod was called zarmod.
if exist "zarmod.ini" del /q "zarmod.ini" && echo Deleted zarmod.ini.
if exist "logs\zarmod-*.txt" del /q "logs\zarmod-*.txt" && echo Deleted the old zarmod logs.
if exist "zarmod-v*.zip" del /q "zarmod-v*.zip" && echo Deleted the old zarmod zip.
if exist "zarmod_owners.txt" del /q "zarmod_owners.txt" && echo Deleted zarmod_owners.txt.
if exist "zarmod\" if /i not "%~dp0"=="%CD%\zarmod\" rmdir /s /q "zarmod" && echo Deleted the old zarmod folder.
set "BK=steam_cloud_backup_fireteam"
if not exist "%BK%" if exist "steam_cloud_backup_zarmod" set "BK=steam_cloud_backup_zarmod"

rem 3. The save backup, only if asked, and never if it is the only copy.
if exist "%BK%" (
  echo.
  if not exist "steam_cloud" (
    echo %BK% is kept: your steam_cloud folder is missing, so the backup may be your only copy of your saves.
  ) else (
    echo %BK% is a copy of your saves from before the mod was installed.
    choice /c YN /n /m "Delete the save backup? [Y/N] "
    if errorlevel 2 (
      echo Kept %BK%.
    ) else (
      rmdir /s /q "%BK%" && echo Deleted %BK%.
    )
  )
)

rem 4. This folder.
echo.
choice /c YN /n /m "Also delete the Fireteam folder this script is in? [Y/N] "
if errorlevel 2 (
  echo Kept the Fireteam folder. You can delete it yourself any time.
  echo.
  echo Fireteam removed.
  pause
  exit /b 0
)
echo Fireteam removed. The Fireteam folder will be deleted when you press a key.
pause
rem Leaves the batch file before deleting its folder.
(goto) 2>nul & rmdir /s /q "%~dp0"
