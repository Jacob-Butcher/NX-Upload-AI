Place a CJK font here before building:/n/n  copy C:/Windows/Fonts/msyh.ttc romfs/font/msyh.ttc   (Windows)
  or download Noto Sans SC and rename to msyh.ttc

Font files are git-ignored (Microsoft YaHei is licensed; Noto is an open alternative).
The build fails at link time only if TTF cannot open the file at runtime, so make sure
the font exists before flashing the NRO.
