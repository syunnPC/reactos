ps
start ntsh /c ntelf
set first=%LASTPID%
start ntsh /c ntpie.elf
wait %LASTPID%
echo first-pie=%ERRORLEVEL%
wait %first%
echo first-static=%ERRORLEVEL%
ntelf
echo static=%ERRORLEVEL%
ntelf.elf
echo named=%ERRORLEVEL%
set NTELF_TEST=環境
ntelf.elf "test value" "日本語" ""
echo arguments=%ERRORLEVEL%
ntpie.elf
echo pie=%ERRORLEVEL%
ntinterp.elf
echo interpreter=%ERRORLEVEL%
start ntelf
set child=%LASTPID%
start ntpie.elf
wait %LASTPID%
echo wait-pie=%ERRORLEVEL%
wait %child%
echo wait-static=%ERRORLEVEL%
ntsh /c exit 23
echo native=%ERRORLEVEL%
cd ..
ntelf
echo path=%ERRORLEVEL%
system32\ntelf
echo relative=%ERRORLEVEL%
\SystemRoot\system32\ntelf
echo absolute=%ERRORLEVEL%
ntsh /c exit 24
echo native-path=%ERRORLEVEL%
ps
