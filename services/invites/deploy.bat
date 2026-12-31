@echo off
rem Puts the invite server on Cloudflare. Needs Node.js and a Cloudflare account (a browser opens to log in).
rem   deploy.bat           uploads the server
rem   deploy.bat keys      also asks for the relay key: needed the first time, or when the key changes
rem The relay key comes from the Cloudflare dashboard: Realtime, TURN Server, create a key. Never put it in the repository.
rem The address it prints goes into INVITE_SERVICE_URL in the Makefile.
setlocal
cd /d "%~dp0"
where npx >nul 2>nul || (echo Node.js was not found, install it from nodejs.org. & pause & exit /b 1)
call npx --yes wrangler@4 deploy || goto failed
if /i not "%~1"=="keys" goto done
echo.
echo Paste the ID of the relay key. It is the short one, not the secret.
call npx --yes wrangler@4 secret put TURN_KEY_ID || goto failed
echo Paste the secret of the relay key. It is the long one.
call npx --yes wrangler@4 secret put TURN_KEY_SECRET || goto failed
:done
echo Done.
pause
exit /b 0
:failed
echo Something went wrong, see above.
pause
exit /b 1
