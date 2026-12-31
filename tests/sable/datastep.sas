%let year = 2026;
data sales;
  infile datalines dlm=',' dsd;
  input region :$10. month amount :comma8. date :date9.;
  format amount dollar10.2 date date9.;
  datalines;
East,1,"1,200",05JAN2026
West,1,950,10JAN2026
East,2,1100.5,03FEB2026
West,2,,14FEB2026
East,3,1300,01MAR2026
;
run;
proc print data=sales; title "Sales &year"; run;
proc sort data=sales; by region month; run;
data totals;
  set sales;
  by region;
  retain running;
  if first.region then running = 0;
  running + amount;
  if last.region then output;
  keep region running;
run;
proc print data=totals noobs; run;
data arr;
  array q{4} q1-q4 (10 20 30 40);
  do i = 1 to dim(q);
    q{i} = q{i} * 2;
  end;
  s = sum(of q1-q4);
  m = mean(of q{*});
  length word $ 12;
  word = upcase(substr('hello world', 1, 5)) || '-' || strip(put(s, 8.));
  n = countw('a b  c');
  sc = scan('one,two,three', 2, ',');
  cx = catx('/', 'a', ' b ', '', 'c');
  d = mdy(12, 25, 2026);
  wd = weekday(d);
  dt = put(d, worddate.);
  idx = index('banana', 'nan');
  tr = tranwrd('a cat sat', 'at', 'og');
  ifc = ifc(s > 100, 'big', 'small');
  drop i;
run;
proc print data=arr noobs; title; run;
data loop;
  do x = 1 to 3; do y = 'a', 'b'; output; end; end;
run;
proc print data=loop; run;
data w;
  n = 0;
  do while (n < 5); n + 1; end;
  do until (n >= 8); n = n + 1; end;
  select (n);
    when (8) msg = 'eight';
    otherwise msg = 'other';
  end;
  put n= msg=;
run;
data _null_;
  set sales;
  call symputx('lastregion', region);
run;
%put Last region is &lastregion;
%macro show(ds, n=2);
  proc print data=&ds(obs=&n); run;
%mend;
%show(sales)
%show(sales, n=1)
/* LAG, DIF, RETAIN with arrays, column input, @@ and missing values */
data series;
  input t v @@;
  prev = lag(v);
  change = dif(v);
  datalines;
1 10 2 12 3 . 4 15
;
proc print data=series noobs; run;
data cols;
  input name $ 1-6 score 8-10;
  datalines;
Ann     91
Bartho 100
;
proc print data=cols; run;
data _null_;
  x = .;
  y = x + 1;
  z = sum(x, 1);
  put y= z=;
  if x < 0 then put 'missing is smaller than any number';
run;
