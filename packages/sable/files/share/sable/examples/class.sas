/* class.sas: a DATA step, then PROC SORT, PRINT, MEANS and FREQ.
   Run it with: sable /usr/share/sable/examples/class.sas */
title 'A small class';

data class;
  input name $ sex $ age height weight;
  length group $ 5;
  bmi = round(weight / height**2 * 703, 0.1);
  if age >= 13 then group = 'teen';
  else group = 'child';
  datalines;
Alice  F 13 56.5  84.0
Bob    M 12 59.0  99.5
Carol  F 14 62.8 102.5
Dan    M 11 51.3  50.5
Eve    F 12 57.5  77.0
Frank  M 15 66.5 112.0
;
run;

proc sort data=class;
  by sex descending age;
run;

proc print data=class;
  var name sex age bmi group;
run;

proc means data=class n mean std min max maxdec=1;
  class sex;
  var height weight;
run;

proc freq data=class;
  tables sex*group / nocol nopercent;
run;

/* FIRST. and LAST. with BY, a sum statement and PUT */
data _null_;
  set class;
  by sex;
  if first.sex then total = 0;
  total + weight;
  if last.sex then put sex= 'total weight is ' total;
run;
