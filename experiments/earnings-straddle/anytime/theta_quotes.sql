-- Part 4: quotes for trading, only from the complete prices. Run after rows.sql in theta/work (see run.sh).
set memory_limit='3500MB'; set threads=3; set temp_directory='anytime/tmp'; set preserve_insertion_order=false;
copy (select c.date d,c.act_symbol s,c.expiration x,c.strike k,(c.call_put='Call') cl,c.bid,c.ask,c.delta dl from read_parquet('new/*.parquet') c semi join rows r on r.d=c.date and r.s=c.act_symbol and r.x=c.expiration
  where c.bid>0 and c.ask>=c.bid order by 1,2,3,4,5) to 'anytime/quotes.parquet' (compression zstd);
