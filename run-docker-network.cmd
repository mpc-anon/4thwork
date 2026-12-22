@echo off
setlocal
cd /d "%~dp0"
docker version --format "{{.Server.Version}}" >nul 2>&1
if errorlevel 1 (
    echo Run this file from a Windows terminal with access to Docker Desktop.
    exit /b 1
)
set "MODE="
set "TUNE="
set "SMOKE_MODE="
set "PREFIX=network"
if /I "%~1"=="distributed" (
    set "MODE=--distributed"
    set "PREFIX=distributed"
)
if /I "%~1"=="tune" (
    set "MODE=--distributed"
    set "TUNE=--tune"
    set "PREFIX=tune"
)
if /I "%~1"=="profile" (
    set "MODE=--distributed"
    set "TUNE=--profile-match"
    set "PREFIX=match-profile"
)
if /I "%~1"=="beaver" (
    set "MODE=--distributed"
    set "TUNE=--beaver"
    set "SMOKE_MODE=--beaver"
    set "PREFIX=beaver-pilot"
)
if /I "%~1"=="beaver-full" (
    set "MODE=--distributed"
    set "TUNE=--beaver --full-scale"
    set "SMOKE_MODE=--beaver"
    set "PREFIX=beaver-full"
)
if /I "%~1"=="beaver-online" (
    set "MODE=--distributed"
    set "TUNE=--beaver --full-scale --online-only"
    set "SMOKE_MODE=--beaver --online-only"
    set "PREFIX=beaver-online"
)
if /I "%~1"=="beaver-prepared" (
    set "MODE=--distributed"
    set "TUNE=--beaver --online-only --prepared-gather"
    set "SMOKE_MODE=--beaver --online-only --prepared-gather"
    set "PREFIX=beaver-prepared"
)
if /I "%~1"=="beaver-prepared-full" (
    set "MODE=--distributed"
    set "TUNE=--beaver --online-only --prepared-gather --full-scale"
    set "SMOKE_MODE=--beaver --online-only --prepared-gather"
    set "PREFIX=beaver-prepared-full"
)
set "RUN=%PREFIX%-%RANDOM%-%RANDOM%"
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
    docker run --rm --network none --cap-add NET_ADMIN --mount "type=bind,source=%OUT%,target=/results" -e ALIGN_ISOLATED_NETWORK=1 -e "ALIGN_IMAGE_ID=%IMAGE_ID%" "%IMAGE_ID%" python3 -m bench.network %%P --smoke %MODE% %SMOKE_MODE% --output /results/%%P-smoke >> "%LOG%" 2>&1
    if errorlevel 1 goto failed
)
if defined MODE (
    docker run -d --name "4thwork-%RUN%" --network none --cap-add NET_ADMIN --mount "type=bind,source=%OUT%,target=/results" -e ALIGN_ISOLATED_NETWORK=1 -e "ALIGN_IMAGE_ID=%IMAGE_ID%" "%IMAGE_ID%" sh -c "lan_status=0; python3 -m bench.network lan --distributed %TUNE% --output /results/lan || lan_status=$?; python3 -m bench.network wan --distributed %TUNE% --output /results/wan || exit $?; exit $lan_status"
    if errorlevel 1 goto failed
    echo Progress: docker logs --tail 30 4thwork-%RUN%
    echo Results: "%OUT%"
    exit /b 0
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
