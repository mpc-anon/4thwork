@echo off
setlocal
cd /d "%~dp0"
docker version --format "{{.Server.Version}}" >nul 2>&1
if errorlevel 1 (
    echo Run this file from a Windows terminal with access to Docker Desktop.
    exit /b 1
)
set "RUN=network-%RANDOM%-%RANDOM%"
set "OUT=%CD%\results\%RUN%"
mkdir "%OUT%"
if errorlevel 1 exit /b 1
set "LOG=%OUT%\build-and-smoke.log"
echo Building TCP benchmark. Log: "%LOG%"
docker build --platform linux/amd64 --target network -t 4thwork-network . > "%LOG%" 2>&1
if errorlevel 1 goto failed
for /f "delims=" %%I in ('docker image inspect 4thwork-network --format "{{.Id}}"') do set "IMAGE_ID=%%I"
if not defined IMAGE_ID goto failed
for %%P in (lan wan) do (
    echo Verifying %%P TCP benchmark...
    docker run --rm --network none --cap-add NET_ADMIN --mount "type=bind,source=%OUT%,target=/results" -e ALIGN_ISOLATED_NETWORK=1 "%IMAGE_ID%" python3 -m bench.network %%P --smoke --output /results/%%P-smoke >> "%LOG%" 2>&1
    if errorlevel 1 goto failed
)
for %%P in (lan wan) do (
    docker run -d --name "4thwork-%RUN%-%%P" --network none --cap-add NET_ADMIN --mount "type=bind,source=%OUT%,target=/results" -e ALIGN_ISOLATED_NETWORK=1 -e "ALIGN_IMAGE_ID=%IMAGE_ID%" "%IMAGE_ID%" python3 -m bench.network %%P --output /results/%%P
    if errorlevel 1 goto failed
    echo Progress: docker logs --tail 30 4thwork-%RUN%-%%P
)
echo Results: "%OUT%"
exit /b 0

:failed
echo Build, smoke test, or launch failed. Log: "%LOG%"
exit /b 1
