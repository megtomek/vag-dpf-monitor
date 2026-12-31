#include "event_recorder.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/application.h"
#include <esp_heap_caps.h>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <limits>

namespace esphome::dpf_log_archive {
void EventRecorder::setup() {
  event_=static_cast<Event *>(heap_caps_calloc(1,sizeof(Event),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  evidence_=static_cast<Evidence *>(heap_caps_calloc(1,sizeof(Evidence),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  context_=static_cast<Context *>(heap_caps_calloc(1,sizeof(Context),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if (!context_) ESP_LOGW("dpf_events","Optional event context unavailable; legacy recording still enabled");
  if (!event_ || !evidence_ || nvs_open("dpf_events",NVS_READWRITE,&nvs_)!=ESP_OK) { mark_failed(); return; }
  nvs_get_u32(nvs_,"boot",&boot_); ++boot_;
  nvs_set_u32(nvs_,"boot",boot_); nvs_commit(nvs_);
  // Scan physical slots without moving or erasing legacy event0/event1.
  for (size_t slot=0;slot<ARCHIVE_SLOTS;++slot) {
    char key[16]; snprintf(key,sizeof(key),"event%u",unsigned(slot));
    size_t size=sizeof(Event);
    const auto rc=nvs_get_blob(nvs_,key,event_,&size);
    if(rc==ESP_ERR_NVS_NOT_FOUND) { slot_usable_[slot]=true; continue; }
    if(rc!=ESP_OK || size!=sizeof(Event) || !valid_event_(*event_)) {
      // Do not overwrite an unreadable or unknown-format record.
      ESP_LOGW("dpf_events","Archive slot %u unreadable; left untouched",unsigned(slot));
      continue;
    }
    slot_usable_[slot]=true;
    if(event_->sequence>sequence_) sequence_=event_->sequence;
    const bool evidence_valid=load_evidence_(slot,*event_,evidence_);
    update_saved_summary_(slot,*event_,evidence_valid);
  }
  memset(event_,0,sizeof(Event));
  memset(evidence_,0,sizeof(Evidence));
  event_recorder=this;
  web_server_base::global_web_server_base->add_handler(this);
  ESP_LOGI("dpf_events","Event recorder ready: 3 min prebuffer, 5 s sample, five persistent events");
}
void EventRecorder::record_did(uint16_t did,const uint8_t *data,size_t length) {
  if (demo_) return;
  if (did==0x14F5) {
    pressure_seen_=length==2;
    if (pressure_seen_) {
      pressure_hpa_=(uint16_t(data[0])<<8)|data[1];
      pressure_ms_=millis();
    }
    return;
  }
  if (did==0x1156) {
    distance_seen_=length==4;
    if(distance_seen_) {
      distance_m_=(uint32_t(data[0])<<24)|(uint32_t(data[1])<<16)|(uint32_t(data[2])<<8)|data[3];
      distance_ms_=millis();
    }
    return;
  }
  for (size_t i=0;i<CHANNELS;++i) if (IDS[i]==did) {
    const size_t expected=i==3 || i>=5 ? 1 : (i==4 ? 4 : 2);
    if (length!=expected) { seen_[i]=false; return; }
    uint32_t raw=0; for(size_t j=0;j<length;++j) raw=(raw<<8)|data[j];
    values_[i]=raw; times_[i]=millis(); seen_[i]=true; return;
  }
}
void EventRecorder::record_rpm_q4(uint16_t raw) {
  if (demo_) return;
  rpm_q4_=raw; rpm_ms_=millis(); rpm_seen_=true;
}
EventRecorder::ContextRow EventRecorder::make_context_row_(uint32_t now) const {
  ContextRow x{};
  if (pressure_seen_ && uint32_t(now-pressure_ms_)<=15000) { x.pressure_hpa=pressure_hpa_; x.valid|=1; }
  if (rpm_seen_ && uint32_t(now-rpm_ms_)<=15000) { x.rpm_q4=rpm_q4_; x.valid|=2; }
  return x;
}
bool EventRecorder::load_context_(size_t slot,const Event &saved, Context *context) {
  if(slot>=ARCHIVE_SLOTS) return false;
  char key[16]; snprintf(key,sizeof(key),"context%u",unsigned(slot));
  size_t size=sizeof(Context);
  return nvs_get_blob(nvs_,key,context,&size)==ESP_OK &&
      size==offsetof(Context,rows)+saved.count*sizeof(ContextRow) && context->magic==CONTEXT_MAGIC && context->sequence==saved.sequence &&
      context->boot==saved.boot && context->count==saved.count;
}
ObservationSample EventRecorder::observation_sample_(const Row &r, const EvidenceRow &x) {
  return {r.ms,x.distance_m,int32_t(r.raw[1]),int32_t(int16_t(r.raw[2])),
          (float(r.raw[0])-2731)/10,x.alarm_state,
          bool(r.valid&1),bool(x.valid&1), (r.valid&6)==6};
}
RegenObservation EventRecorder::summarize_(const Event &saved, const Evidence &details) {
  RegenObservation observation;
  for(size_t i=0;i<saved.count;++i)
    observation.update(observation_sample_(saved.rows[i],details.rows[i]));
  return observation;
}
size_t EventRecorder::append_observation_(char *text, size_t capacity, const ContextRow &context,
                                          const ObservationResult &observation) {
  // A row adds at most 64 bytes; caller reserves 320 bytes per row.
  size_t used=0;
  used+=snprintf(text+used,capacity-used,",");
  if(context.valid&1) used+=snprintf(text+used,capacity-used,"%u",unsigned(context.pressure_hpa));
  used+=snprintf(text+used,capacity-used,",");
  if(context.valid&2) used+=snprintf(text+used,capacity-used,"%.2f",double(context.rpm_q4)/4);
  used+=snprintf(text+used,capacity-used,",%s,%u,%u",phase_name(observation.phase),
    unsigned(observation.reset_marker),unsigned(observation.soot_drop_marker));
  return used;
}
bool EventRecorder::valid_event_(const Event &saved) {
  return saved.magic==MAGIC && saved.sequence!=0 && saved.count>0 && saved.count<=LIMIT &&
         saved.reason>=1 && saved.reason<=4;
}
bool EventRecorder::read_slot_(size_t slot,Event *saved) {
  if(slot>=ARCHIVE_SLOTS) return false;
  char key[16]; snprintf(key,sizeof(key),"event%u",unsigned(slot));
  size_t size=sizeof(Event);
  return nvs_get_blob(nvs_,key,saved,&size)==ESP_OK && size==sizeof(Event) && valid_event_(*saved);
}
size_t EventRecorder::choose_slot_() const {
  size_t oldest=ARCHIVE_SLOTS;
  for(size_t slot=0;slot<ARCHIVE_SLOTS;++slot) {
    if(!slot_usable_[slot]) continue;
    if(slot_sequence_[slot]==0) return slot; // do not evict before the archive is full
    if(oldest==ARCHIVE_SLOTS || slot_sequence_[slot]<slot_sequence_[oldest]) oldest=slot;
  }
  return oldest;
}
void EventRecorder::save_(uint32_t reason) {
  if(active_slot_>=ARCHIVE_SLOTS) return;
  event_->reason=reason;
  char key[16]; snprintf(key,sizeof(key),"event%u",unsigned(active_slot_));
  // Commit the real base event first. Never allow a failed optional sidecar
  // to make the event unavailable, and never retry in a different slot.
  if(nvs_set_blob(nvs_,key,event_,sizeof(Event))!=ESP_OK || nvs_commit(nvs_)!=ESP_OK) {
    ESP_LOGE("dpf_events","Event checkpoint failed; recent data remains RAM only");
    checkpoint_=millis();
    return;
  }
  bool evidence_valid=false;
  if(evidence_->magic==EVIDENCE_MAGIC) {
    evidence_->count=event_->count;
    snprintf(key,sizeof(key),"evidence%u",unsigned(active_slot_));
    evidence_valid=nvs_set_blob(nvs_,key,evidence_,sizeof(Evidence))==ESP_OK && nvs_commit(nvs_)==ESP_OK;
    if(!evidence_valid) ESP_LOGW("dpf_events","Evidence checkpoint failed; base event is saved");
  }
  update_saved_summary_(active_slot_,*event_,evidence_valid);
  if(context_ && context_->magic==CONTEXT_MAGIC && evidence_valid) {
    context_->count=event_->count;
    snprintf(key,sizeof(key),"context%u",unsigned(active_slot_));
    if(nvs_set_blob(nvs_,key,context_,offsetof(Context,rows)+event_->count*sizeof(ContextRow))!=ESP_OK ||
       nvs_commit(nvs_)!=ESP_OK)
      ESP_LOGW("dpf_events","Context checkpoint failed; base event is saved");
  }
  ESP_LOGI("dpf_events","Saved event %lu: %lu samples, reason=%lu, slot=%u",
           (unsigned long)event_->sequence,(unsigned long)event_->count,(unsigned long)reason,unsigned(active_slot_));
  checkpoint_=millis();
}
void EventRecorder::update_saved_summary_(size_t slot,const Event &saved,bool evidence_valid) {
  if(slot>=ARCHIVE_SLOTS || !valid_event_(saved)) return;
  if(slot_sequence_[slot]==0) ++stored_event_count_;
  slot_sequence_[slot]=saved.sequence;
  if(saved.sequence<summary_sequence_) return;
  summary_sequence_=saved.sequence;
  last_saved_reason_=saved.reason;
  last_saved_boot_=saved.boot;
  last_saved_duration_s_=(saved.rows[saved.count-1].ms-saved.rows[0].ms)/1000;
  last_observation_=RegenObservation{};
  if(evidence_valid && evidence_ && evidence_->magic==EVIDENCE_MAGIC && evidence_->sequence==saved.sequence &&
     evidence_->boot==saved.boot && evidence_->count==saved.count)
    last_observation_=summarize_(saved,*evidence_);
}
void EventRecorder::start_() {
  active_slot_=choose_slot_();
  if(active_slot_>=ARCHIVE_SLOTS || sequence_==std::numeric_limits<uint32_t>::max()) {
    ESP_LOGE("dpf_events","No usable archive slot or sequence exhausted; existing events left untouched");
    return;
  }
  memset(event_,0,sizeof(Event)); event_->magic=MAGIC; event_->sequence=++sequence_; event_->boot=boot_;
  memset(evidence_,0,sizeof(Evidence));
  evidence_->magic=EVIDENCE_MAGIC; evidence_->sequence=event_->sequence; evidence_->boot=boot_;
  if(context_) {
    memset(context_,0,sizeof(Context));
    context_->magic=CONTEXT_MAGIC; context_->sequence=event_->sequence; context_->boot=boot_;
  }
  const size_t oldest=(pre_head_+PRE-pre_count_)%PRE;
  for(size_t i=0;i<pre_count_;++i) {
    const size_t slot=(oldest+i)%PRE;
    evidence_->rows[event_->count]=pre_evidence_[slot];
    if(context_) context_->rows[event_->count]=pre_context_[slot];
    event_->rows[event_->count++]=pre_[slot];
  }
  // Include exact 1 s alarm transitions from the prebuffer, plus its baseline state.
  const uint32_t start=event_->count ? event_->rows[0].ms : millis();
  for(size_t i=0;i<alarm_count_;++i) {
    const auto &change=alarm_changes_[(alarm_head_+CHANGES-alarm_count_+i)%CHANGES];
    if(int32_t(change.ms-start)>=0) append_change_(change);
  }
  live_observation_=RegenObservation{};
  live_phase_=ObservationPhase::UNAVAILABLE;
  for(size_t i=0;i<event_->count;++i)
    live_phase_=live_observation_.update(observation_sample_(event_->rows[i],evidence_->rows[i])).phase;
  active_=true; cooling_=false; save_(1);
}
void EventRecorder::loop() {
  if(restart_requested_.exchange(false)) restart_at_=millis()+1000;
  if(restart_at_ && int32_t(millis()-restart_at_)>=0) App.safe_reboot();
  if(test_requested_.exchange(false)) create_test_();
  if(demo_) return;
  const uint32_t now=millis(); if(now-tick_<5000 || !event_) return; tick_=now;
  Row row{}; row.ms=now;
  for(size_t i=0;i<CHANNELS;++i) { row.raw[i]=values_[i]; if(seen_[i] && now-times_[i]<=15000) row.valid|=1U<<i; }
  const EvidenceRow extra=make_evidence_row_(row);
  const ContextRow context=make_context_row_(now);
  {
    std::lock_guard<std::mutex> lock(trip_mutex_);
    trip_[trip_head_]={row,ecu_link_,extra,context}; trip_head_=(trip_head_+1)%trip_.size();
    if(trip_count_<trip_.size()) ++trip_count_;
  }
  pre_context_[pre_head_]=context;
  pre_evidence_[pre_head_]=extra;
  pre_[pre_head_]=row; pre_head_=(pre_head_+1)%PRE; if(pre_count_<PRE) ++pre_count_;
  const bool fresh=(row.valid&1)!=0;
  const float temperature=(float(values_[0])-2731)/10;
  if(!active_) {
    if(fresh && temperature>=450 && temperature<=1200) {
      if(!hot_) { hot_=true; hot_since_=now; }
      if(now-hot_since_>=15000) { start_(); hot_=false; }
    } else hot_=false;
    return;
  }
  if(event_->count<LIMIT) {
    evidence_->rows[event_->count]=extra;
    if(context_) context_->rows[event_->count]=context;
    event_->rows[event_->count++]=row;
    live_phase_=live_observation_.update(observation_sample_(row,extra)).phase;
  }
  uint32_t reason=1;
  if(!fresh) reason=3; // Loss of data is not successful completion.
  else if(temperature<450) {
    if(!cooling_) { cooling_=true; cool_since_=now; }
    if(now-cool_since_>=120000) reason=2;
  } else cooling_=false;
  if(event_->count>=LIMIT) reason=4;
  if(reason!=1) { save_(reason); active_=false; hot_=false; }
  else if(now-checkpoint_>=60000) save_(1);
}
bool EventRecorder::parse_event_path_(std::string_view path,uint32_t &sequence) {
  constexpr std::string_view prefix="/dpf/events/", suffix=".csv";
  if(path.size()<=prefix.size()+suffix.size() || path.substr(0,prefix.size())!=prefix ||
     path.substr(path.size()-suffix.size())!=suffix) return false;
  const auto digits=path.substr(prefix.size(),path.size()-prefix.size()-suffix.size());
  if(digits.size()>10 || digits.front()=='0') return false;
  uint32_t value=0;
  for(char digit:digits) {
    if(digit<'0' || digit>'9') return false;
    const uint32_t n=uint32_t(digit-'0');
    if(value>(std::numeric_limits<uint32_t>::max()-n)/10) return false;
    value=value*10+n;
  }
  sequence=value;
  return true;
}
void EventRecorder::list_events_(web_server_idf::AsyncWebServerRequest *request,Event *scratch) {
  struct Entry { uint32_t sequence, boot, count, reason, duration_s; };
  std::array<Entry,ARCHIVE_SLOTS> entries{};
  size_t count=0;
  for(size_t slot=0;slot<ARCHIVE_SLOTS;++slot) if(read_slot_(slot,scratch)) {
    entries[count++]={scratch->sequence,scratch->boot,scratch->count,scratch->reason,
      (scratch->rows[scratch->count-1].ms-scratch->rows[0].ms)/1000};
  }
  // Five entries at most: bounded insertion sort without heap allocation.
  for(size_t i=1;i<count;++i) {
    const Entry e=entries[i];
    size_t j=i;
    while(j>0 && entries[j-1].sequence<e.sequence) { entries[j]=entries[j-1]; --j; }
    entries[j]=e;
  }
  char text[1024];
  size_t used=snprintf(text,sizeof(text),"{\"capacity\":5,\"events\":[");
  for(size_t i=0;i<count;++i) {
    const auto &e=entries[i];
    used+=snprintf(text+used,sizeof(text)-used,"%s{\"sequence\":%lu,\"boot\":%lu,\"samples\":%lu,\"reason\":%lu,\"duration_s\":%lu}",
      i?",":"",(unsigned long)e.sequence,(unsigned long)e.boot,(unsigned long)e.count,
      (unsigned long)e.reason,(unsigned long)e.duration_s);
  }
  snprintf(text+used,sizeof(text)-used,"]}");
  request->send(200,"application/json",text);
}
bool EventRecorder::canHandle(web_server_idf::AsyncWebServerRequest *request) const {
  char url[web_server_idf::AsyncWebServerRequest::URL_BUF_SIZE]; const auto path=request->url_to(url);
  uint32_t selected=0;
  return (request->method()==HTTP_GET && (path=="/dpf/events.json" || parse_event_path_(std::string_view(path.c_str(),path.size()),selected) ||
     path=="/dpf/event.csv" || path=="/dpf/event-status" || path=="/dpf/trip.csv" || path=="/dpf/event-test.csv")) ||
    (request->method()==HTTP_POST && (path=="/dpf/event-test-create" || path=="/dpf/event-test-restart"));
}
void EventRecorder::handleRequest(web_server_idf::AsyncWebServerRequest *request) {
  char url[web_server_idf::AsyncWebServerRequest::URL_BUF_SIZE]; const auto path=request->url_to(url);
  if(path=="/dpf/event-test-restart") {
    size_t size=0;
    if(nvs_get_blob(nvs_,"test_event",nullptr,&size)!=ESP_OK || size!=sizeof(Event)) { request->send(409,"text/plain","Create and download a TEST before restarting"); return; }
    restart_requested_.store(true); request->send(200,"text/plain","Restart queued; TEST remains in NVS, trip RAM buffer will clear"); return;
  }
  if(path=="/dpf/event-test-create") {
    test_requested_.store(true); request->send(200,"text/plain","Test queued. Synthetic data uses a separate storage key and never activates the alarm."); return;
  }
  if(path=="/dpf/trip.csv") { download_trip_(request); return; }
  const bool is_test=path=="/dpf/event-test.csv";
  // Read committed snapshots only: no lock in the CAN/UI path.
  auto *saved=static_cast<Event *>(heap_caps_malloc(sizeof(Event),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!saved) { request->send(503,"text/plain","Insufficient memory"); return; }
  if(path=="/dpf/events.json") {
    list_events_(request,saved); heap_caps_free(saved); return;
  }
  uint32_t selected=0;
  const bool selected_request=parse_event_path_(std::string_view(path.c_str(),path.size()),selected);
  uint32_t best=0;
  size_t best_slot=ARCHIVE_SLOTS;
  if(is_test) {
    size_t size=sizeof(Event);
    if(nvs_get_blob(nvs_,"test_event",saved,&size)!=ESP_OK || size!=sizeof(Event) || saved->magic!=MAGIC || saved->reason!=100 || saved->count>LIMIT) {
      heap_caps_free(saved); request->send(404,"text/plain","No saved TEST event"); return;
    }
    best=1;
  }
  if(!is_test) {
    for(size_t slot=0;slot<ARCHIVE_SLOTS;++slot) if(read_slot_(slot,saved)) {
      if((selected_request && saved->sequence==selected) || (!selected_request && saved->sequence>best)) {
        best=saved->sequence; best_slot=slot;
        if(selected_request) break;
      }
    }
    if(!best) {
      heap_caps_free(saved);
      request->send(path=="/dpf/event-status"?200:404,"text/plain",
          selected_request ? "Zdarzenie nie jest juz dostepne; odswiez liste." :
          "Brak zapisanego zdarzenia. Zapis uruchamia sie automatycznie przy EGT3 >=450 C przez 15 s.");
      return;
    }
    // A slot can be overwritten while a request scans NVS. Check identity
    // again, and never return a newer event under an older event's filename.
    if(!read_slot_(best_slot,saved) || saved->sequence!=best) {
      heap_caps_free(saved); request->send(409,"text/plain","Zapis zmienil sie; odswiez liste."); return;
    }
  }
  if(path=="/dpf/event-status") {
    RegenObservation observation;
    auto *status_details=static_cast<Evidence *>(heap_caps_malloc(sizeof(Evidence),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    const bool known=status_details && load_evidence_(best_slot,*saved,status_details);
    if(known) observation=summarize_(*saved,*status_details);
    heap_caps_free(status_details);
    char text[640]; snprintf(text,sizeof(text),"Zdarzenie %lu, probki %lu. Stan %lu (1=zapis/checkpoint, 2=schlodzenie, 3=utrata danych, 4=limit). %s W pamieci: %lu/5; czas zapisu: %lu s. Reset dystansu: %s. Spadek obu odczytow sadzy: %s (obserwacje, nie status ECU).",
      (unsigned long)saved->sequence,(unsigned long)saved->count,(unsigned long)saved->reason,
      saved->boot!=boot_ && saved->reason==1 ? "Przerwane restartem/zasilaniem; dostepny ostatni checkpoint." : "",
      (unsigned long)stored_event_count_,(unsigned long)last_saved_duration_s_,
      known ? (observation.reset_seen()?"zaobserwowany":"niezaobserwowany") : "brak danych",
      known ? (observation.soot_drop_seen()?"zaobserwowany":"niezaobserwowany") : "brak danych");
    heap_caps_free(saved); request->send(200,"text/plain; charset=utf-8",text); return;
  }
  auto *details=static_cast<Evidence *>(heap_caps_malloc(sizeof(Evidence),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!details) { heap_caps_free(saved); request->send(503,"text/plain","Insufficient evidence memory"); return; }
  const bool extended=!is_test && load_evidence_(best_slot,*saved,details);
  auto *context=extended ? static_cast<Context *>(heap_caps_malloc(sizeof(Context),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)) : nullptr;
  const bool context_available=context && load_context_(best_slot,*saved,context);
  // Keep old v1/v2 and TEST export unchanged without a matching sidecar.
  const size_t capacity=16384+saved->count*320;
  auto *text=static_cast<char *>(heap_caps_malloc(capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!text) { heap_caps_free(context); heap_caps_free(details); heap_caps_free(saved); request->send(503,"text/plain","Insufficient memory"); return; }
  size_t used=snprintf(text,capacity,"# %s; event=%lu; boot=%lu; reason=%lu; sampling=5s; checkpoint=60s\n"
    "# Reason 1=recording checkpoint, 2=temperature below 450C for 120s, 3=data lost, 4=capacity; none proves ECU regeneration\n"
    "# Times are milliseconds since source boot. Empty fields mean stale/unavailable. Raw values are hex bytes, not decoded status bits.\n"
    "%s",
    is_test ? "TEST ONLY - SYNTHETIC DATA - NOT ECU REGENERATION" : "DPF estimated event",
    (unsigned long)saved->sequence,(unsigned long)saved->boot,(unsigned long)saved->reason,
    extended ? "" : "ms,valid_mask,egt3_c,soot_calc_g,soot_meas_g,115B_raw,12E7_raw,134F_raw,11C1_raw\n");
  if(extended) {
    used+=snprintf(text+used,capacity-used,"# evidence_schema=2; alarm_state 0=unavailable 1=inactive 2=active; alarm_reason 0=initial 1=hot_threshold 2=cooling 3=data_lost 4=mode_change; trend=g/min over >=120s up to ~180s, observation only; overflow=%lu\n",(unsigned long)details->changes_overflow);
    for(size_t i=0;i<details->changes_count;++i) {
      const auto &c=details->changes[i];
      used+=snprintf(text+used,capacity-used,"# alarm_transition_ms=%lu; state=%u; reason=%u\n",(unsigned long)c.ms,c.state,c.reason);
    }
    if(context_available)
      used+=snprintf(text+used,capacity-used,"# context_schema=1; pressure hPa; rpm; phase and markers are observations only\n");
    used+=snprintf(text+used,capacity-used,"ms,valid_mask,egt3_c,soot_calc_g,soot_meas_g,115B_raw,12E7_raw,134F_raw,11C1_raw,distance_since_regen_km,soot_calc_trend_g_min,soot_meas_trend_g_min,alarm_state,alarm_change_ms,alarm_reason%s\n",
      context_available ? ",dpf_delta_pressure_hpa,engine_rpm,observed_phase,distance_reset_marker,soot_drop_marker" : "");
  }
  RegenObservation observation;
  for(size_t i=0;i<saved->count;++i) {
    const auto &r=saved->rows[i]; used+=snprintf(text+used,capacity-used,"%lu,%02X",(unsigned long)r.ms,r.valid);
    for(size_t j=0;j<CHANNELS;++j) {
      if(!(r.valid&(1U<<j))) { text[used++]=','; continue; }
      if(j==0) used+=snprintf(text+used,capacity-used,",%.1f",(float(r.raw[j])-2731)/10);
      else if(j<=2) used+=snprintf(text+used,capacity-used,",%.2f",j==2 ? float(int16_t(r.raw[j]))/100 : float(r.raw[j])/100);
      else used+=snprintf(text+used,capacity-used,j==4 ? ",%08lX" : ",%02lX",(unsigned long)r.raw[j]);
    }
    if(extended) {
      const auto &x=details->rows[i];
      used+=snprintf(text+used,capacity-used,",");
      if(x.valid&1) used+=snprintf(text+used,capacity-used,"%.3f",double(x.distance_m)/1000);
      used+=snprintf(text+used,capacity-used,",");
      if(x.valid&2) used+=snprintf(text+used,capacity-used,"%.4f",x.calc_trend_g_min);
      used+=snprintf(text+used,capacity-used,",");
      if(x.valid&4) used+=snprintf(text+used,capacity-used,"%.4f",x.meas_trend_g_min);
      used+=snprintf(text+used,capacity-used,",%u,%lu,%u",x.alarm_state,(unsigned long)x.alarm_change_ms,x.alarm_reason);
      if(context_available) used+=append_observation_(text+used,capacity-used,context->rows[i],
        observation.update(observation_sample_(r,x)));
    }
    text[used++]='\n';
  }
  heap_caps_free(context);
  heap_caps_free(details);
  heap_caps_free(saved);
  auto *response=request->beginResponse(200,"text/csv",reinterpret_cast<const uint8_t *>(text),used);
  char filename[96];
  if(selected_request) snprintf(filename,sizeof(filename),"attachment; filename=monitor-dpf-event-%lu.csv",(unsigned long)best);
  response->addHeader("Content-Disposition",is_test ? "attachment; filename=monitor-dpf-TEST.csv" :
      (selected_request ? filename : "attachment; filename=monitor-dpf-event.csv"));
  response->addHeader("Cache-Control","no-store");
  request->send(response); heap_caps_free(text);
}
void EventRecorder::create_test_() {
  auto *test=static_cast<Event *>(heap_caps_calloc(1,sizeof(Event),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!test) return;
  test->magic=MAGIC; test->boot=boot_; test->reason=100; test->count=2;
  for(size_t i=0;i<2;++i) {
    test->rows[i].ms=i*5000; test->rows[i].valid=7;
    test->rows[i].raw[0]=8731; test->rows[i].raw[1]=2000-i*100; test->rows[i].raw[2]=1900-i*100;
  }
  const esp_err_t result=nvs_set_blob(nvs_,"test_event",test,sizeof(Event));
  if(result==ESP_OK && nvs_commit(nvs_)==ESP_OK) ESP_LOGI("dpf_events","Synthetic TEST saved separately; real event and alarm unchanged");
  else ESP_LOGE("dpf_events","Synthetic TEST persistence failed");
  heap_caps_free(test);
}
void EventRecorder::download_trip_(web_server_idf::AsyncWebServerRequest *request) {
  auto *snapshot=static_cast<TripRow *>(heap_caps_malloc(sizeof(TripRow)*120,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  auto *text=static_cast<char *>(heap_caps_malloc(49152,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!snapshot || !text) { heap_caps_free(snapshot); heap_caps_free(text); request->send(503,"text/plain","Insufficient memory"); return; }
  size_t count;
  {
    std::lock_guard<std::mutex> lock(trip_mutex_); count=trip_count_;
    const size_t oldest=(trip_head_+trip_.size()-count)%trip_.size();
    for(size_t i=0;i<count;++i) snapshot[i]=trip_[(oldest+i)%trip_.size()];
  }
  size_t used=snprintf(text,49152,"# Ordinary drive: last 120 samples, nominal 10 minutes; RAM only; reset clears this buffer\n"
    "# ecu_link_fresh reflects recent diagnostic communication; valid_mask reflects freshness of each recorded DID\n"
    "# evidence_schema=2; alarm state/reason codes as in event.csv; trends are observation only, not an ECU flag\n"
    "# context_schema=1; pressure hPa; rpm; phase and markers are observations only\n"
    "ms,ecu_link_fresh,valid_mask,egt3_c,soot_calc_g,soot_meas_g,115B_raw,12E7_raw,134F_raw,11C1_raw,distance_since_regen_km,soot_calc_trend_g_min,soot_meas_trend_g_min,alarm_state,alarm_change_ms,alarm_reason,dpf_delta_pressure_hpa,engine_rpm,observed_phase,distance_reset_marker,soot_drop_marker\n");
  RegenObservation observation;
  for(size_t i=0;i<count;++i) {
    const auto &r=snapshot[i].row;
    used+=snprintf(text+used,49152-used,"%lu,%u,%02X",(unsigned long)r.ms,snapshot[i].ecu_link,r.valid);
    for(size_t j=0;j<CHANNELS;++j) {
      if(!(r.valid&(1U<<j))) { text[used++]=','; continue; }
      if(j==0) used+=snprintf(text+used,49152-used,",%.1f",(float(r.raw[j])-2731)/10);
      else if(j<=2) used+=snprintf(text+used,49152-used,",%.2f",j==2 ? float(int16_t(r.raw[j]))/100 : float(r.raw[j])/100);
      else used+=snprintf(text+used,49152-used,j==4 ? ",%08lX" : ",%02lX",(unsigned long)r.raw[j]);
    }
    const auto &x=snapshot[i].evidence;
    used+=snprintf(text+used,49152-used,",");
    if(x.valid&1) used+=snprintf(text+used,49152-used,"%.3f",double(x.distance_m)/1000);
    used+=snprintf(text+used,49152-used,",");
    if(x.valid&2) used+=snprintf(text+used,49152-used,"%.4f",x.calc_trend_g_min);
    used+=snprintf(text+used,49152-used,",");
    if(x.valid&4) used+=snprintf(text+used,49152-used,"%.4f",x.meas_trend_g_min);
    used+=snprintf(text+used,49152-used,",%u,%lu,%u",x.alarm_state,(unsigned long)x.alarm_change_ms,x.alarm_reason);
    used+=append_observation_(text+used,49152-used,snapshot[i].context,observation.update(observation_sample_(r,x)));
    text[used++]='\n';
  }
  heap_caps_free(snapshot);
  auto *response=request->beginResponse(200,"text/csv",reinterpret_cast<const uint8_t *>(text),used);
  response->addHeader("Content-Disposition","attachment; filename=monitor-dpf-drive.csv"); response->addHeader("Cache-Control","no-store");
  request->send(response); heap_caps_free(text);
}
bool EventRecorder::load_evidence_(size_t slot,const Event &saved,Evidence *details) {
  if(slot>=ARCHIVE_SLOTS) return false;
  char key[16]; snprintf(key,sizeof(key),"evidence%u",unsigned(slot));
  size_t size=sizeof(Evidence);
  return nvs_get_blob(nvs_,key,details,&size)==ESP_OK &&
      size==sizeof(Evidence) && details->magic==EVIDENCE_MAGIC && details->sequence==saved.sequence &&
      details->boot==saved.boot && details->count==saved.count && details->changes_count<=CHANGES;
}
void EventRecorder::append_change_(const AlarmChange &change) {
  if(evidence_->changes_count<CHANGES) evidence_->changes[evidence_->changes_count++]=change;
  else evidence_->changes_overflow=1; // Explicitly report truncation; never invent transitions.
}
void EventRecorder::record_alarm(uint32_t now,bool valid,bool active,uint8_t cause) {
  if(demo_ && cause!=4) return;
  const uint8_t state=valid ? (active?2:1) : 0;
  if(alarm_initialized_ && state==alarm_state_) return;
  uint8_t reason=cause;
  if(!reason && alarm_initialized_) reason=!valid?3:(active?1:(alarm_state_==2?2:0));
  alarm_initialized_=true; alarm_state_=state; alarm_reason_=reason; alarm_change_ms_=now;
  const AlarmChange change{now,state,reason,0};
  alarm_changes_[alarm_head_]=change; alarm_head_=(alarm_head_+1)%CHANGES;
  if(alarm_count_<CHANGES) ++alarm_count_;
  ESP_LOGI("dpf_events","Estimated alarm transition: ms=%lu state=%u reason=%u (not ECU completion)",(unsigned long)now,state,reason);
  // Capture the 1 s decision time, including a loss transition just after the last 5 s sample.
  if(evidence_ && evidence_->magic==EVIDENCE_MAGIC && event_->count &&
      (active_ || uint32_t(now-event_->rows[event_->count-1].ms)<=15000)) {
    append_change_(change); save_(active_?1:event_->reason);
  }
}
const char *EventRecorder::alarm_observation() const {
  if(demo_) return "DEMO: brak oceny ECU";
  if(alarm_state_==2) return "ALARM SZACOWANY AKTYWNY";
  if(alarm_state_==0) return "BRAK DANYCH: ocena przerwana";
  if(alarm_reason_==2) return "SCHLODZENIE: alarm wygaszony; koniec cyklu niepotwierdzony";
  return "BRAK ALARMU: koniec cyklu niepotwierdzony";
}
void EventRecorder::set_demo(bool enabled) {
  if(enabled==demo_) return;
  if(enabled) {
    record_alarm(millis(),false,false,4);
    if(active_) { save_(3); active_=false; }
  }
  demo_=enabled;
  pre_count_=pre_head_=0; hot_=cooling_=false;
  distance_seen_=pressure_seen_=rpm_seen_=false;
  for(auto &seen:seen_) seen=false;
  if(!enabled) { alarm_initialized_=false; alarm_count_=alarm_head_=0; }
}
EventRecorder::EvidenceRow EventRecorder::make_evidence_row_(const Row &row) {
  EvidenceRow x{};
  x.alarm_state=alarm_state_; x.alarm_reason=alarm_reason_; x.alarm_change_ms=alarm_change_ms_;
  if(distance_seen_ && uint32_t(row.ms-distance_ms_)<=15000) { x.distance_m=distance_m_; x.valid|=1; }
  // Oldest-to-current slope across a continuous 2-3 min window, no extrapolation.
  if(!pre_count_) return x;
  const size_t oldest=(pre_head_+PRE-pre_count_)%PRE;
  const Row &base=pre_[oldest];
  const uint32_t elapsed=row.ms-base.ms;
  if(elapsed<120000 || elapsed>200000) return x;
  for(size_t channel=1;channel<=2;++channel) {
    bool continuous=(row.valid&(1U<<channel))!=0;
    uint32_t previous=base.ms;
    for(size_t i=0;i<pre_count_ && continuous;++i) {
      const Row &prior=pre_[(oldest+i)%PRE];
      continuous=(prior.valid&(1U<<channel)) && uint32_t(prior.ms-previous)<=10000;
      previous=prior.ms;
    }
    if(!continuous || uint32_t(row.ms-previous)>10000) continue;
    const float first=channel==2 ? float(int16_t(base.raw[channel]))/100 : float(base.raw[channel])/100;
    const float last=channel==2 ? float(int16_t(row.raw[channel]))/100 : float(row.raw[channel])/100;
    const float slope=(last-first)*60000.0f/elapsed;
    if(channel==1) { x.calc_trend_g_min=slope; x.valid|=2; }
    else { x.meas_trend_g_min=slope; x.valid|=4; }
  }
  return x;
}

}
