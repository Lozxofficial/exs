/* sales.sas: INFILE with DSD, formats, arrays, macro variables and PROC SQL.
   Run it with: sable /usr/share/sable/examples/sales.sas */
%let top = 2;

data sales;
  infile datalines dsd;
  input region :$8. q1-q4;
  array q{4} q1-q4;
  total = sum(of q{*});
  best = 1;
  do i = 2 to dim(q);
    if q{i} > q{best} then best = i;
  end;
  format total dollar10.;
  drop i;
  datalines;
North,120,135,150,170
South,90,95,80,110
East,200,180,210,190
West,60,75,85,95
;
run;

title "Top &top regions";
proc sql outobs=&top;
  select region, total, best label='Best quarter'
    from sales
    order by total desc;
quit;

proc sql;
  select count(*) into :n from sales;
  select avg(total) format=dollar10.1 as average from sales;
quit;
%put There are &n regions.;

title 'Quarters as rows';
proc transpose data=sales out=byq;
  var q1-q4;
  id region;
run;
proc print data=byq noobs; run;
