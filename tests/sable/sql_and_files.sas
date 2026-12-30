data people;
  input id name $ dept $;
  datalines;
1 Ann  IT
2 Ben  HR
3 Cid  IT
4 Dee  OPS
;
data pay;
  input id salary;
  datalines;
1 5000
2 4200
3 6100
5 3900
;
data both;
  merge people(in=a) pay(in=b);
  by id;
  if a and b;
run;
proc print; run;
proc sql;
  create table summary as
    select dept, count(*) as n, avg(salary) as avg_sal format=8.1, max(salary) as top
    from people as p inner join pay as s on p.id = s.id
    group by dept
    order by avg_sal desc;
  select * from summary;
  select name, salary, salary / sum(salary) as share format=percent8.1
    from people p left join pay s on p.id = s.id
    where name ne 'Dee';
  select count(*) into :npeople from people;
  select name into :names separated by ', ' from people order by name desc;
quit;
%put &npeople people: &names;
proc transpose data=pay out=wide prefix=s;
  var salary;
  id id;
run;
proc print data=wide; run;
proc means data=both noprint;
  class dept;
  var salary;
  output out=stats mean=avg sum=total;
run;
proc print data=stats; run;
libname keep 'lib';
data keep.saved; set both; run;
proc contents data=keep.saved; run;
proc export data=both outfile='both.csv' dbms=csv replace; run;
proc import datafile='both.csv' out=back dbms=csv replace; run;
proc print data=back(where=(salary > 5000)); run;
proc datasets lib=work nolist; delete back; quit;
