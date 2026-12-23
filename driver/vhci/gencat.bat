cd %1
if exist vhci_cat del /s /q vhci_cat
mkdir vhci_cat
cd vhci_cat
copy ..\SWUSB.sys
copy ..\SWUSB.inf
copy ..\SWUSB_root.inf
inf2cat /driver:.\ /os:%2 /uselocaltime
if /I "%USBIP_WIN_SKIP_SIGN%"=="1" goto :copycat
signtool sign /fd SHA256 /f %3 /p usbip SWUSB.cat
:copycat
copy /y SWUSB.cat ..
cd ..
del /s /q vhci_cat
