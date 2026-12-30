-- One row per report with the exact model inputs. Must match common.py; `parity` in the bot tests checks it.
create or replace view model_inputs as
with j as (select b.*, opt.* exclude(s,rep), opt.m_l/b.px_l iml from base b join opt on opt.s=b.s and opt.rep=b.rep where b.nd>=60 and b.rv63>0.003)
select s "symbol", rep report_date, lg as_of, en entry_date, ex exit_date, x expiry, spr_l/m_l sprl,
 rv63, iml, amc, lpx, rv5, rv21, rv252, pk21, rv5/rv63 r5_63, rv21/rv63 r21_63, rv63/nullif(rv252,0) r63_252, ret5, ret21, ret63, ldv, vsurge, maxr, h_n, h_rel,
 h_mean/rv63 hm_rv, h_med/rv63 hmed_rv, h_max/rv63 hmax_rv, h_last/rv63 hlast_rv, h_sd/rv63 hsd_rv, h_days, se_rel, vix, vixch, mon, an_n, an_disp, an_rev, an_grow, an_yld, sdisp, su_abs, su_beat, su_sd,
 iml/rv63 im_rv, iv_l, iv_l/(rv63*sqrt(252)) iv_rv, iv_near-iv_far term, (try_cast(iv_current as double)-try_cast(iv_year_low as double))/nullif(try_cast(iv_year_high as double)-try_cast(iv_year_low as double),0) ivrank, try_cast(iv_current as double)/nullif(try_cast(iv_week_ago as double),0) iv_wk, try_cast(iv_current as double)/nullif(try_cast(iv_month_ago as double),0) iv_mo, try_cast(iv_current as double)/nullif(try_cast(hv_current as double),0) iv_hv,
 (x-ex)::int dte, h_mean/iml hmean_im, h_med/iml hmed_im, h_last/iml hlast_im, h_max/iml hmax_im
from j;
