#!/usr/bin/env bash
# Writes ex-dividend dates and amounts for the SPDR funds from the issuer's workbook.
# Usage: extract_exdates.sh <unzipped_xlsx_dir> <output_csv>
set -euo pipefail
dir=${1:?unzipped workbook}; out=${2:?output csv}
perl -0777 -e '
  my ($strings, $sheet) = @ARGV;
  open my $s, "<", $strings or die; my $t = <$s>; my @shared;
  while ($t =~ m{<si>(.*?)</si>}sg) { my $x = $1; my $v = join "", $x =~ m{<t[^>]*>([^<]*)</t>}g; push @shared, $v; }
  open my $w, "<", $sheet or die; my $d = <$w>;
  my %keep = map { $_ => 1 } qw(SPY XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY);
  my @rows;
  while ($d =~ m{<row [^>]*>(.*?)</row>}sg) {
    my $r = $1; my %c;
    while ($r =~ m{<c r="([A-Z]+)\d+"([^>]*?)(?:/>|>(.*?)</c>)}sg) {
      my ($col, $attr, $body) = ($1, $2, $3 // "");
      my ($v) = $body =~ m{<v>([^<]*)</v>}; next unless defined $v;
      $c{$col} = $attr =~ /t="s"/ ? $shared[$v] : $v;
    }
    next unless $keep{$c{B} // ""};
    my $e = $c{D}; my $iso;
    if ($e =~ m{^(\d+)/(\d+)/(\d{4})$}) { $iso = sprintf "%04d-%02d-%02d", $3, $1, $2; }
    elsif ($e =~ /^\d+(\.0)?$/) { my @g = gmtime(($e - 25569) * 86400); $iso = sprintf "%04d-%02d-%02d", $g[5] + 1900, $g[4] + 1, $g[3]; }
    else { die "bad ex-date for $c{B}: $e"; }
    push @rows, "$c{B},$iso,$c{G}";
  }
  print "symbol,ex_date,dividend\n", map { "$_\n" } sort @rows;
' "$dir/xl/sharedStrings.xml" "$dir/xl/worksheets/sheet1.xml" > "$out"
