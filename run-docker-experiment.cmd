@echo off
setlocal
cd /d "%~dp0"
docker version --format "{{.Server.Version}}" >nul 2>&1
if errorlevel 1 (
    echo Cannot access Docker. Run this file in the Windows terminal where docker version shows Server.
    exit /b 1
)
set "RUN=matrix-%RANDOM%-%RANDOM%"
if not exist results mkdir results
if errorlevel 1 exit /b 1
set "RUNLOG=%CD%\results\%RUN%-build-and-smoke.log"
echo Building Linux image. Build and smoke logs: "%RUNLOG%"
docker build --platform linux/amd64 --target experiment -t 4thwork-experiment . > "%RUNLOG%" 2>&1
if errorlevel 1 goto failed
docker run --rm 4thwork-experiment align-native 3 8 intersection 1 >> "%RUNLOG%" 2>&1
if errorlevel 1 goto failed
docker run --rm 4thwork-experiment align-native 3 8 difference 1 >> "%RUNLOG%" 2>&1
if errorlevel 1 goto failed
docker run --rm 4thwork-experiment align-native 10 8 difference 1 >> "%RUNLOG%" 2>&1
if errorlevel 1 goto failed
for /f "delims=" %%I in ('docker image inspect 4thwork-experiment --format "{{.Id}}"') do set "IMAGE_ID=%%I"
docker run -d --name "4thwork-%RUN%" --mount "type=bind,source=%CD%\results,target=/results" -e "ALIGN_IMAGE_ID=%IMAGE_ID%" 4thwork-experiment python3 -m bench.run --parties 3 5 10 --exponents 16 17 18 19 20 --queries intersection difference --jobs 2 --threads 1 --output "/results/%RUN%"
if errorlevel 1 goto failed
echo Results: "%CD%\results\%RUN%"
echo Progress: docker logs --tail 30 4thwork-%RUN%
exit /b 0

:failed
echo Build, smoke test, or launch failed. See "%RUNLOG%".
exit /b 1
