package org.arrakis.oracle;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;
import com.fasterxml.jackson.databind.node.ArrayNode;
import com.fasterxml.jackson.databind.node.ObjectNode;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import org.apache.beam.sdk.Pipeline;
import org.apache.beam.sdk.coders.StringUtf8Coder;
import org.apache.beam.sdk.io.TextIO;
import org.apache.beam.sdk.options.PipelineOptionsFactory;
import org.apache.beam.sdk.testing.TestStream;
import org.apache.beam.sdk.testing.PAssert;
import org.apache.beam.sdk.transforms.*;
import org.apache.beam.sdk.transforms.windowing.*;
import org.apache.beam.sdk.values.*;
import org.joda.time.Instant;

/** DirectRunner oracle. Each invocation is one symbol because Beam TestStream has one watermark. */
public final class BeamOracle {
  private static final ObjectMapper JSON = new ObjectMapper();
  private record Input(String line, String type, String symbol, long eventMs, long receiveNs,
                       String occurrence, long ordinal, long watermarkMs, boolean terminal,
                       long sourceReceiveNs, String sourceClockDomain) {}
  private static List<Input> read(Path input, String symbol, long maxBytes, int maxMessages,
                                  boolean retainAllSymbols) throws Exception {
    if(Files.size(input)>maxBytes)throw new IllegalArgumentException("input exceeds --max-bytes");
    List<Input> result = new ArrayList<>();Map<String,String> occurrences=new HashMap<>();
    List<String> lines=Files.readAllLines(input);
    if(lines.size()>maxMessages)throw new IllegalArgumentException("input exceeds --max-messages");
    for(int index=0;index<lines.size();index++){
      String line=lines.get(index);JsonNode n=JSON.readTree(line);String type=n.path("type").asText();
      if(!retainAllSymbols&&!symbol.equals(n.path("symbol").asText()))continue;
      long ordinal=n.path("input_ordinal").asLong(index);
      if("trade".equals(type)){
        String occurrence=n.path("occurrence_id").asText();if(occurrence.isEmpty())throw new IllegalArgumentException("trade occurrence_id is required");
        ObjectNode payload=((ObjectNode)n.deepCopy());payload.remove("input_ordinal");payload.remove("receive_monotonic_ns");String canonicalPayload=normalized(JSON.writeValueAsString(payload));
        String old=occurrences.putIfAbsent(occurrence,canonicalPayload);if(old!=null){if(!old.equals(canonicalPayload))throw new IllegalArgumentException("repeated occurrence_id has conflicting payload");continue;}
        ObjectNode tagged=(ObjectNode)n.deepCopy();tagged.put("input_ordinal",ordinal);line=JSON.writeValueAsString(tagged);
        result.add(new Input(line,type,n.path("symbol").asText(),n.path("event_time_ms").asLong(),n.path("receive_monotonic_ns").asLong(),occurrence,ordinal,0,false,n.path("source_receive_monotonic_ns").asLong(),n.path("source_clock_domain").asText()));
      }else if("watermark".equals(type))result.add(new Input(line,type,n.path("symbol").asText(),0,n.path("receive_monotonic_ns").asLong(),"",ordinal,n.path("watermark_ms").asLong(),n.path("terminal").asBoolean(false),0,""));
      else throw new IllegalArgumentException("unsupported shared record type "+type);
    }
    return result;
  }
  private static String normalized(String line) throws Exception {
    JsonNode node=JSON.readTree(line);TreeMap<String,Object> sorted=new TreeMap<>();
    node.fields().forEachRemaining(e->{JsonNode v=e.getValue();if(v.isNumber())sorted.put(e.getKey(),v.decimalValue().setScale(9,java.math.RoundingMode.HALF_EVEN).stripTrailingZeros().toPlainString());else sorted.put(e.getKey(),v);});return JSON.writeValueAsString(sorted);
  }
  public static void main(String[] args) throws Exception {
    Map<String,String> a = new HashMap<>();
    for (int i=0; i<args.length; i+=2) a.put(args[i], args[i+1]);
    String symbol = Objects.requireNonNull(a.get("--symbol"), "--symbol is required");
    long lagMs = Long.parseLong(a.getOrDefault("--watermark-lag-ms", "5000"));
    String watermarkMode=a.getOrDefault("--watermark-mode","heuristic");
    boolean feedIdleness=watermarkMode.equals("feed-idleness");
    int intervalSeconds=Integer.parseInt(a.getOrDefault("--interval-seconds","60"));
    boolean compareCore=Boolean.parseBoolean(a.getOrDefault("--compare-core-fields","false"));
    if(!Set.of("heuristic","explicit","feed-idleness").contains(watermarkMode))throw new IllegalArgumentException("watermark mode must be heuristic, explicit, or feed-idleness");
    if(intervalSeconds!=60&&intervalSeconds!=300)throw new IllegalArgumentException("--interval-seconds must be 60 or 300; 300 uses finalized 1m Beam bars as inputs");
    Path input = Path.of(Objects.requireNonNull(a.get("--input"), "--input is required"));
    Path expectedPath = Path.of(Objects.requireNonNull(a.get("--expected"), "--expected is required"));
    long maxBytes=Long.parseLong(a.getOrDefault("--max-bytes",String.valueOf(256L*1024*1024)));
    int maxMessages=Integer.parseInt(a.getOrDefault("--max-messages","5000000"));
    if(maxBytes<=0||maxMessages<=0)throw new IllegalArgumentException("input limits must be positive");
    List<Input> values = read(input, symbol,maxBytes,maxMessages,feedIdleness);
    if(values.stream().noneMatch(x->x.type().equals("trade"))) throw new IllegalArgumentException("no trades for symbol " + symbol);
    if((watermarkMode.equals("heuristic")||feedIdleness)&&values.stream().anyMatch(x->x.type().equals("watermark")))throw new IllegalArgumentException("input includes explicit watermark records; use --watermark-mode explicit");
    if(watermarkMode.equals("explicit")&&values.stream().noneMatch(x->x.type().equals("watermark")))throw new IllegalArgumentException("explicit mode requires watermark records");
    TestStream.Builder<String> stream = TestStream.create(StringUtf8Coder.of());
    long maxEvent = 0, previousReceive = 0, previousWatermark=Long.MIN_VALUE;boolean terminal=false;
    final long idleTimeoutNs=500_000_000L, allowedLatenessMs=5_000L;
    final class Candidate { long maxEvent, watermark, receiveNs; boolean hasReceive; }
    Map<String,Candidate> candidates=new HashMap<>(); Set<String> lateOccurrences=new TreeSet<>(); String sourceDomain="";
    TestStream<String> completeStream=null;
    for (Input value : values) {
      if(terminal)throw new IllegalArgumentException("records follow terminal progress");
      if(value.receiveNs() < previousReceive) throw new IllegalArgumentException("receive time regressed in original input order");
      previousReceive = value.receiveNs();
      if(value.type().equals("watermark")){
        if(watermarkMode.equals("explicit")){if(value.watermarkMs()<previousWatermark)throw new IllegalArgumentException("explicit watermark regressed");previousWatermark=value.watermarkMs();if(value.terminal()){completeStream=stream.advanceWatermarkToInfinity();previousWatermark=Long.MAX_VALUE;terminal=true;}else stream=stream.advanceWatermarkTo(new Instant(value.watermarkMs()));}
        continue;
      }
      if(feedIdleness){
        String nextDomain=value.sourceClockDomain();
        if(!sourceDomain.isEmpty()&&!nextDomain.equals(sourceDomain)){for(Candidate c:candidates.values())c.hasReceive=false;}
        sourceDomain=nextDomain;
        for(Candidate c:candidates.values())if(c.hasReceive&&value.sourceReceiveNs()>=c.receiveNs&&
            value.sourceReceiveNs()-c.receiveNs>=idleTimeoutNs&&c.maxEvent>c.watermark){c.watermark=c.maxEvent;if(value.symbol().equals(symbol)){} }
        Candidate c=candidates.computeIfAbsent(value.symbol(),k->new Candidate());
        c.maxEvent=Math.max(c.maxEvent,value.eventMs());
        long candidate=Math.max(0,c.maxEvent-allowedLatenessMs);
        if(candidate>c.watermark)c.watermark=candidate;
        if(!value.sourceClockDomain().isEmpty()){c.receiveNs=value.sourceReceiveNs();c.hasReceive=true;}
        Candidate target=candidates.get(symbol);long targetWatermark=target==null?Long.MIN_VALUE:target.watermark;
        if(targetWatermark>previousWatermark){previousWatermark=targetWatermark;stream=stream.advanceWatermarkTo(new Instant(targetWatermark));}
        if(symbol.equals(value.symbol())){
          if(targetWatermark!=Long.MIN_VALUE&&((value.eventMs()/60000)*60000+60000)<=targetWatermark)lateOccurrences.add(value.occurrence());
          else stream=stream.addElements(org.apache.beam.sdk.values.TimestampedValue.of(value.line(),new Instant(value.eventMs())));
        }
        continue;
      }
      if(!symbol.equals(value.symbol()))continue;
      if(watermarkMode.equals("explicit")&&previousWatermark!=Long.MIN_VALUE&&
          ((value.eventMs()/60000)*60000+60000)<=previousWatermark)lateOccurrences.add(value.occurrence());
      stream = stream.addElements(org.apache.beam.sdk.values.TimestampedValue.of(value.line(),
          new Instant(value.eventMs())));
      if(watermarkMode.equals("heuristic")){maxEvent = Math.max(maxEvent, value.eventMs());long candidate = Math.max(0, maxEvent - lagMs);previousWatermark=candidate;stream = stream.advanceWatermarkTo(new Instant(candidate));}
    }
    if(completeStream==null)completeStream=stream.advanceWatermarkToInfinity();
    Pipeline p = Pipeline.create(PipelineOptionsFactory.create());
    PCollection<String> raw = p.apply("Replay event-time input", completeStream);
    PCollection<KV<String, String>> keyed = raw.apply("Extract symbol key", ParDo.of(new DoFn<String, KV<String,String>>() {
      @ProcessElement public void process(@Element String line, OutputReceiver<KV<String,String>> out) throws Exception {
        JsonNode n = JSON.readTree(line); out.output(KV.of(n.path("symbol").asText(), line));
      }
    }));
    final long outputWatermark=previousWatermark;
    PCollection<KV<String, Iterable<String>>> grouped = keyed.apply(Window.<KV<String,String>>into(FixedWindows.of(org.joda.time.Duration.standardMinutes(1)))
        .withAllowedLateness(org.joda.time.Duration.ZERO)).apply(GroupByKey.create());
    PCollection<String> bars = grouped.apply("Canonical bar aggregation", ParDo.of(new DoFn<KV<String,Iterable<String>>,String>() {
      @ProcessElement public void process(@Element KV<String,Iterable<String>> kv, BoundedWindow window, OutputReceiver<String> out) throws Exception {
        // TestStream must terminate at infinity to complete a DirectRunner pipeline. Do not let its
        // test-end sentinel finalize windows beyond the last real input watermark.
        if(outputWatermark==Long.MIN_VALUE||window.maxTimestamp().getMillis()>=outputWatermark)return;
        List<JsonNode> trades = new ArrayList<>();
        for(String line: kv.getValue()) trades.add(JSON.readTree(line));
        trades.sort(Comparator.comparingLong((JsonNode n)->n.path("event_time_ms").asLong())
            .thenComparingLong(n->n.path("receive_monotonic_ns").asLong())
            .thenComparingLong(n->n.path("input_ordinal").asLong()));
        if(trades.isEmpty()) return;
        long start=(trades.get(0).path("event_time_ms").asLong()/60000)*60000;
        double open=trades.get(0).path("price").asDouble(), high=open, low=open, close=open;
        long closeEvent=Long.MIN_VALUE,maxReceive=0,minReceive=Long.MAX_VALUE;
        for(JsonNode t:trades){double px=t.path("price").asDouble(); high=Math.max(high,px);low=Math.min(low,px);long received=t.has("received_timestamp_unix_ms")?t.path("received_timestamp_unix_ms").asLong()*1000000:t.path("receive_monotonic_ns").asLong();maxReceive=Math.max(maxReceive,received);minReceive=Math.min(minReceive,received);long event=t.path("event_time_ms").asLong();if(event>closeEvent){close=px;closeEvent=event;}}
        // The production C++ aggregator accumulates volume and records occurrence
        // IDs in input receive order. OHLC uses event-time ordering above.
        List<JsonNode> volumeTrades=new ArrayList<>(trades);
        volumeTrades.sort(Comparator.comparingLong((JsonNode n)->n.path("receive_monotonic_ns").asLong())
            .thenComparingLong(n->n.path("input_ordinal").asLong()));
        double volume=0;ArrayNode occurrenceIds=JSON.createArrayNode();
        for(JsonNode t:volumeTrades){volume+=t.path("volume").asDouble();occurrenceIds.add(t.path("occurrence_id").asText());}
        ObjectNode result=JSON.createObjectNode(); result.put("bar_id",kv.getKey()+":1m:"+start);result.put("symbol",kv.getKey());result.put("interval","1m");result.put("window_start_ms",start);
        result.put("window_end_ms",start+60000);result.put("open",open);result.put("high",high);result.put("low",low);
        result.put("close",close);result.put("volume",volume);result.put("trade_count",trades.size());
        result.put("first_trade_time_ms",trades.get(0).path("event_time_ms").asLong());result.put("last_trade_time_ms",trades.get(trades.size()-1).path("event_time_ms").asLong());
        result.put("source_min_received_timestamp_unix_ms",minReceive/1000000);result.put("source_max_received_timestamp_unix_ms",maxReceive/1000000);
        if(!compareCore)result.set("trade_event_ids",occurrenceIds);out.output(normalized(JSON.writeValueAsString(result)));
      }
    }));
    PCollection<String> outputBars=bars;
    if(intervalSeconds==300){
      PCollection<KV<String,String>> finalizedMinuteBars=bars.apply("Key finalized 1m bars",ParDo.of(new DoFn<String,KV<String,String>>(){
        @ProcessElement public void process(@Element String line,OutputReceiver<KV<String,String>> out)throws Exception{JsonNode n=JSON.readTree(line);out.output(KV.of(n.path("symbol").asText(),line));}
      }));
      PCollection<KV<String,Iterable<String>>> fiveMinuteGroups=finalizedMinuteBars
          .apply(Window.<KV<String,String>>into(FixedWindows.of(org.joda.time.Duration.standardMinutes(5)))
              .withAllowedLateness(org.joda.time.Duration.ZERO)).apply(GroupByKey.create());
      outputBars=fiveMinuteGroups.apply("Aggregate finalized 1m bars into 5m",ParDo.of(new DoFn<KV<String,Iterable<String>>,String>(){
        @ProcessElement public void process(@Element KV<String,Iterable<String>> kv,BoundedWindow window,OutputReceiver<String> out)throws Exception{
          if(outputWatermark==Long.MIN_VALUE||window.maxTimestamp().getMillis()>=outputWatermark)return;
          List<JsonNode> minutes=new ArrayList<>();for(String line:kv.getValue())minutes.add(JSON.readTree(line));
          minutes.sort(Comparator.comparingLong((JsonNode n)->n.path("window_start_ms").asLong()));if(minutes.isEmpty())return;
          long start=(minutes.get(0).path("window_start_ms").asLong()/300000)*300000;
          double open=minutes.get(0).path("open").asDouble(),high=open,low=open,close=minutes.get(0).path("close").asDouble(),volume=0;
          long count=0,minReceive=Long.MAX_VALUE,maxReceive=0;ArrayNode ids=JSON.createArrayNode();
          for(JsonNode minute:minutes){high=Math.max(high,minute.path("high").asDouble());low=Math.min(low,minute.path("low").asDouble());close=minute.path("close").asDouble();volume+=minute.path("volume").asDouble();count+=minute.path("trade_count").asLong();minReceive=Math.min(minReceive,minute.path("source_min_received_timestamp_unix_ms").asLong()*1000000);maxReceive=Math.max(maxReceive,minute.path("source_max_received_timestamp_unix_ms").asLong()*1000000);for(JsonNode id:minute.path("trade_event_ids"))ids.add(id.asText());}
          ObjectNode result=JSON.createObjectNode();result.put("bar_id",kv.getKey()+":5m:"+start);result.put("symbol",kv.getKey());result.put("interval","5m");result.put("window_start_ms",start);result.put("window_end_ms",start+300000);
          result.put("open",open);result.put("high",high);result.put("low",low);result.put("close",close);result.put("volume",volume);result.put("trade_count",count);
          result.put("first_trade_time_ms",minutes.get(0).path("first_trade_time_ms").asLong());result.put("last_trade_time_ms",minutes.get(minutes.size()-1).path("last_trade_time_ms").asLong());
          result.put("source_min_received_timestamp_unix_ms",minReceive/1000000);result.put("source_max_received_timestamp_unix_ms",maxReceive/1000000);result.set("trade_event_ids",ids);
          out.output(normalized(JSON.writeValueAsString(result)));
        }
      }));
    }
    List<String> expected=Files.readAllLines(expectedPath).stream().map(x->{try{JsonNode n=JSON.readTree(x);if(compareCore&&n.isObject())((ObjectNode)n).remove("trade_event_ids");return normalized(JSON.writeValueAsString(n));}catch(Exception e){throw new RuntimeException(e);}}).toList();
    if(expected.isEmpty())throw new IllegalArgumentException("expected canonical output must be nonempty");
    PAssert.that(outputBars).containsInAnyOrder(expected);
    if(feedIdleness||a.containsKey("--expected-late")){
      Path latePath=Path.of(Objects.requireNonNull(a.get("--expected-late"),"--expected-late is required for late-set comparison"));
      Set<String> expectedLate=new TreeSet<>();
      for(String line:Files.readAllLines(latePath)){JsonNode n=JSON.readTree(line);expectedLate.add(n.path("source_occurrence_id").asText(n.path("occurrence_id").asText()));}
      if(!lateOccurrences.equals(expectedLate))throw new AssertionError("late-event set differs; Beam="+lateOccurrences+" expected="+expectedLate);
      System.out.println("late-event set: MATCH ("+lateOccurrences.size()+" occurrences; watermark_mode="+watermarkMode+
          (feedIdleness?", feed_idle_timeout_ns="+idleTimeoutNs:"")+")");
    }
    p.run().waitUntilFinish();
    System.out.println("canonical comparison: MATCH (PAssert against "+expected.size()+" expected rows; interval_seconds="+intervalSeconds+")");
    System.out.println("runner=Apache Beam DirectRunner SDK=2.78.0 watermark_mode="+watermarkMode+" lag_ms="+lagMs+" finite_watermark_ms="+outputWatermark+" allowed-lateness=0 interval_seconds="+intervalSeconds+" symbol="+symbol+" rows="+values.stream().filter(x->x.type().equals("trade")).count());
  }
}
