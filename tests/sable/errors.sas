/* errors: each failing step is reported and the program goes on */
data a;
  x = 1 y = 2;
run;
proc print data=nosuch; run;
data b;
  input v;
  w = v * 2;
  if v > . then pos = (v > 0);
  datalines;
3
.
-1
;
proc print data=b; run;
data c; set b; by v; run;
data d;
  x = 'abc';
  if x = 'abc   ' then put 'blank padded compare ok';
  y = 10 / 0;
  put y=;
run;
proc frobnicate; run;
data e; set b; where v ^= .; run;
proc print data=e; run;
