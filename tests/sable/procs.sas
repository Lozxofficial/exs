/* basic data step */
title 'Class roster';
data class;
  input name $ sex $ age height weight;
  bmi = round(weight / (height*height) * 703, 0.1);
  if age >= 13 then group = 'teen';
  else group = 'child';
  datalines;
Alice F 13 56.5 84
Bob M 12 59.0 99.5
Carol F 14 62.8 102.5
Dan M 11 51.3 50.5
Eve F 12 57.5 77
;
run;

proc print data=class;
run;

proc sort data=class out=sorted;
  by sex descending age;
run;

proc print data=sorted noobs;
  var name sex age;
run;

proc means data=class;
  var age height weight;
run;

proc means data=class n mean maxdec=2;
  class sex;
  var height;
run;

proc freq data=class;
  tables sex group sex*group;
run;

data _null_;
  set class end=last;
  total + weight;
  if last then put 'Total weight: ' total;
run;
