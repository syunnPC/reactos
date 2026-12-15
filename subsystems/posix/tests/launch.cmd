cd C:\
set CHECK=引数
C:\PTEST.EXE "with space" "" 日本語 /mnt/c/PTEST.EXE
echo POSIX-STATUS-%ERRORLEVEL%
C:\PCAT.EXE result | C:\PCAT.EXE > C:\OUTPUT
echo PIPE-STATUS-%ERRORLEVEL%
set NTELF_TEST=環境
C:\NTELF.ELF
echo ELF-STATUS-%ERRORLEVEL%
ntsh /c echo CHECK-ShellOK
ps
