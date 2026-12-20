smfirst
echo first=%ERRORLEVEL%
smsecond
echo notloaded=%ERRORLEVEL%
smtest
echo activation=%ERRORLEVEL%
smsecond
echo second=%ERRORLEVEL%
smmissing
echo missing=%ERRORLEVEL%
echo pipe-works | smfirst /copy 2>&1 | type
start smsecond
wait %LASTPID%
echo wait=%ERRORLEVEL%
smfirst
echo reuse=%ERRORLEVEL%
smtest /probe
echo disconnect=%ERRORLEVEL%
smsecond
echo final=%ERRORLEVEL%
smtest /sessions
echo sessions=%ERRORLEVEL%
smtest /foreign
echo foreign=%ERRORLEVEL%
