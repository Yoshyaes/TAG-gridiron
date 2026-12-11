@echo off
rem Builds the engine-independent C++ sim + headless tools with MSVC (Build Tools 2022).
rem   build\SimCalibrate.exe [games=40] [seed=7] [--scores]   -- port of tools/calibrate.ts
rem   build\SimTests.exe                                       -- port of tools/test.ts
rem   build\SimDigest.exe [--bless "reason"]                   -- golden sim digest (QA\golden_sim.txt)
setlocal
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
  echo vcvars64.bat not found at "%VCVARS%"
  exit /b 1
)
call "%VCVARS%" >nul 2>&1 || exit /b 1

cd /d "%~dp0"
if not exist build mkdir build
set "SIM=..\Source\TAGGridiron\Sim"
set FLAGS=/nologo /std:c++17 /O2 /EHsc /W4 /permissive- /utf-8 /I"%SIM%"

echo [1/3] Compiling Sim sources...
cl %FLAGS% /c "%SIM%\League.cpp" "%SIM%\Playbook.cpp" "%SIM%\PlaySim.cpp" "%SIM%\Game.cpp" "%SIM%\Stats.cpp" "%SIM%\Abilities.cpp" "%SIM%\PlaceKick.cpp" "%SIM%\CallAdapt.cpp" "%SIM%\Tackle.cpp" "%SIM%\Block.cpp" /Fobuild\ || exit /b 1
set "OBJS=build\League.obj build\Playbook.obj build\PlaySim.obj build\Game.obj build\Stats.obj build\Abilities.obj build\PlaceKick.obj build\CallAdapt.obj build\Tackle.obj build\Block.obj"
rem (the ball carrier's moves and the option read)
cl %FLAGS% /c "%SIM%\Carrier.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\Carrier.obj"
rem (the user's hand in a pass: Sim/PassInput.cpp)
cl %FLAGS% /c "%SIM%\PassInput.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\PassInput.obj"
cl %FLAGS% /c "%SIM%\QBVision.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\QBVision.obj"
cl %FLAGS% /c "%SIM%\Situational.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\Situational.obj"
cl %FLAGS% /c "%SIM%\WinProb.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\WinProb.obj"
cl %FLAGS% /c "%SIM%\TeamProfile.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\TeamProfile.obj"
cl %FLAGS% /c "%SIM%\Difficulty.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\Difficulty.obj"
cl %FLAGS% /c "%SIM%\WeatherPlay.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\WeatherPlay.obj"
cl %FLAGS% /c "%SIM%\Wear.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\Wear.obj"
cl %FLAGS% /c "%SIM%\QBTraits.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\QBTraits.obj"
cl %FLAGS% /c "%SIM%\Trenches.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\Trenches.obj"
cl %FLAGS% /c "%SIM%\TrenchAndZone.cpp" /Fobuild\ || exit /b 1
set "OBJS=%OBJS% build\TrenchAndZone.obj"

echo [2/3] Building SimCalibrate.exe...
cl %FLAGS% SimCalibrate.cpp %OBJS% /Fobuild\ /Febuild\SimCalibrate.exe || exit /b 1

echo [3/3] Building SimTests.exe...
cl %FLAGS% SimTests.cpp %OBJS% /Fobuild\ /Febuild\SimTests.exe || exit /b 1

echo [+] Building SimDigest.exe (golden sim digest: build\SimDigest.exe checks against QA\golden_sim.txt)...
cl %FLAGS% SimDigest.cpp %OBJS% /Fobuild\ /Febuild\SimDigest.exe || exit /b 1

echo [+] Building SimProof.exe (the legacy list, ratings tables, chase-down grid, determinism: gate rows legacy / determinism)...
cl %FLAGS% SimProof.cpp %OBJS% /Fobuild\ /Febuild\SimProof.exe || exit /b 1

echo [+] Building PlaybookDump.exe...
cl %FLAGS% PlaybookDump.cpp %OBJS% /Fobuild\ /Febuild\PlaybookDump.exe || exit /b 1
cl %FLAGS% ConceptCal.cpp %OBJS% /Fobuild\ /Febuild\ConceptCal.exe || exit /b 1
cl %FLAGS% MoveCal.cpp %OBJS% /Fobuild\ /Febuild\MoveCal.exe || exit /b 1
cl %FLAGS% ReturnCal.cpp %OBJS% /Fobuild\ /Febuild\ReturnCal.exe || exit /b 1
cl %FLAGS% AbilityCal.cpp %OBJS% /Fobuild\ /Febuild\AbilityCal.exe || exit /b 1
cl %FLAGS% CallAdaptCal.cpp %OBJS% /Fobuild\ /Febuild\CallAdaptCal.exe || exit /b 1
cl %FLAGS% WinProbGen.cpp %OBJS% /Fobuild\ /Febuild\WinProbGen.exe || exit /b 1
cl %FLAGS% WearCal.cpp %OBJS% /Fobuild\ /Febuild\WearCal.exe || exit /b 1
cl %FLAGS% QBTraitCal.cpp %OBJS% /Fobuild\ /Febuild\QBTraitCal.exe || exit /b 1

echo Build OK: %~dp0build\SimCalibrate.exe, %~dp0build\SimTests.exe
endlocal
