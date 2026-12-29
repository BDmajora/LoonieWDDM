md x:\w
copy %R%\*.* x:\w
copy %R%\list.txt x:\w
cd /d x:\w
trun.exe list.txt %R%\out %LIMIT%
