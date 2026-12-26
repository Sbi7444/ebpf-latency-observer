"use strict";
const $ = id => document.getElementById(id);
const esc = s => String(s ?? "—").replace(/[&<>"']/g, c =>
    ({"&":"&amp;", "<":"&lt;", ">":"&gt;", '"':"&quot;", "'":"&#39;"}[c]));
const fmt = n => Number.isFinite(n) ? n.toLocaleString("en-US", {maximumFractionDigits:2}) : "—";
const time = n => !Number.isFinite(n) ? "—" : n >= 1e9 ? fmt(n/1e9)+" s" :
    n >= 1e6 ? fmt(n/1e6)+" ms" : n >= 1e3 ? fmt(n/1e3)+" µs" : fmt(n)+" ns";
const cpuLabel = n => n >= 0 ? fmt(n) : "unknown";
const colors = {running:"mint", runnable:"amber", blocked:"blue", unknown:"gray", exited:"red"};
const color = s => "var(--"+(Object.hasOwn(colors,s) ? colors[s] : "gray")+")";
const dot = s => '<i style="background:'+color(s)+'"></i>';
const sum = a => a.reduce((s,n)=>s+n,0);
const names = ["<10 µs","10–100 µs","100 µs–1 ms","1–10 ms","≥10 ms"];
let files=[], live=false, playing=false, source=0, rows=[], pos=0, seq=0, tab=0;
let tid, selectedCall, selectedEvent, zoom=1, pan=100, sort="count", dir=-1;
let skipped=0, invalid=0, busy=false;
const compact = new URLSearchParams(location.search).has("compact");
if (compact) document.body.classList.add("compact");

function quantile(hist, q) {
    if (!hist || !sum(hist)) return null;
    let left = Math.ceil(q*sum(hist));
    return hist.findIndex(x=>(left-=x)<=0);
}
function range(hist, q) {
    const k=quantile(hist,q);
    if(k===null) return "—";
    if(hist.length===5) return names[k];
    if(k===hist.length-1) return "≥"+time(2**k);
    return time(k===0?0:2**k)+"–<"+time(2**(k+1));
}
function merged(row) {
    const hist=Array(32).fill(0);
    for(const c of row.calls||[]) (c.hist||[]).forEach((v,i)=>hist[i]+=v);
    const total=sum(hist);
    return total && (total===row.syscall_count || total===row.timed_syscall_count) ? hist : row.syscall_duration_histogram;
}
const rate=r=>r.syscall_count*1e9/(r.elapsed_ns||1e9);
const mean=r=>{
    if(!r.calls) return;
    const denom=sum(r.calls.map(c=>c.timed_count??c.count));
    return denom ? sum(r.calls.map(c=>c.total_ns))/denom : undefined;
};
const tail=r=>{const h=merged(r), i=quantile(h,.99); return i===null ? null : h.length===5 ? [1e4,1e5,1e6,1e7,1e8][i] : 2**i};
const hex=/^#[0-9A-Fa-f]{6}$/, gray="#8D8D99";
// The server grades each sample once. Unknown or missing grades stay gray.
const shade=c=>hex.test(c)?c:gray;
function tile(label, value, fn, tint, paint) {
    const history=rows.slice(Math.max(0,pos-89),pos+1), values=history.map(fn);
    const max=Math.max(1,...values.filter(Number.isFinite));
    const points=values.map((v,i)=>Number.isFinite(v)
        ? ((i && Number.isFinite(values[i-1]))?"L":"M")+(i*3+1.5)+" "+(31-28*v/max) : "").join(" ");
    const width=3*values.length, id="shade-"+label.replace(/\W/g,"");
    // Each vertex keeps the color of its own sample, so history never repaints.
    const stroke=paint?"url(#"+id+")":"var(--"+tint+")";
    const gradient=paint?'<defs><linearGradient id="'+id+'" gradientUnits="userSpaceOnUse" x1="0" x2="'+width+'" y1="0" y2="0">'+
        history.map((r,i)=>'<stop offset="'+(i*3+1.5)/width+'" stop-color="'+shade(paint(r))+'"/>').join("")+'</linearGradient></defs>':"";
    return '<div class="tile"><small>'+label+'</small><b>'+value+'</b>'+
        '<svg viewBox="0 0 '+width+' 34" preserveAspectRatio="none" aria-label="'+label+' history">'+gradient+
        '<path d="'+points+'" fill="none" stroke="'+stroke+'" stroke-width="2" vector-effect="non-scaling-stroke"/></svg></div>';
}
function distribution(hist,labels=names) {
    const max=Math.max(1,...hist);
    return '<table>'+hist.map((v,i)=>!v&&hist.length>5?"":'<tr><td>'+labels[i]+'</td><td style="width:55%"><div class="track"><span style="background:var(--red);width:'+100*v/max+'%"></span></div></td><td>'+fmt(v)+'</td><td>'+fmt(100*v/sum(hist))+'%</td></tr>').join("")+'</table>';
}
function name(id,row) {
    return esc(row.calls?.find(c=>c.id===id)?.name || "sys_"+id);
}
function inspectEvents(events,origin) {
    return '<div class="scroll"><table><thead><tr><th>Offset</th><th>TID</th><th>CPU</th><th>Evidence</th></tr></thead><tbody>'+
        events.map(e=>'<tr><td>+'+time(e.ts-origin)+'</td><td>'+fmt(e.tid)+'</td><td>'+cpuLabel(e.cpu)+'</td><td>'+dot(e.type)+esc(e.type)+'</td></tr>').join("")+'</tbody></table></div>';
}
function latency(r) {
    const slow=(r.events||[]).filter(e=>e.type==="slow").sort((a,b)=>b.duration_ns-a.duration_ns);
    let html='<div class="grid"><article><h2>Slow calls <small>'+slow.length+' retained</small></h2><div class="scroll">'+
        slow.map((e,i)=>'<button data-i="'+i+'" class="event '+(i===(selectedEvent??0)?"active":"")+'">'+name(e.id,r)+' <small>T'+fmt(e.tid)+'</small><b class="red">'+time(e.duration_ns)+'</b></button>').join("")+'</div>';
    if(!slow.length) html+='<p>No slow events in this sample.</p><small>Use trace mode to capture individual calls above the configured threshold.</small>';
    html+='</article><article>';
    const e=slow[selectedEvent??0];
    let evidence=[];
    if(e) {
        const d=e.duration_ns, start=e.ts-d;
        const parts=[e.run_ns,e.ready_ns,e.blocked_ns];
        parts.push(e.unknown_ns??d-sum(parts));
        if(!parts.every(n=>n>=0)||sum(parts)!==d) parts.splice(0,4,0,0,0,d);
        const states=["running","runnable","blocked","unknown"];
        const labels=["On CPU","Runnable","Blocked","Unknown"];
        const largest=parts.indexOf(Math.max(...parts));
        evidence=rows.slice(0,pos+1).filter(x=>x.end_ns>=start).flatMap(x=>x.events||[])
            .filter(x=>x.tid===e.tid&&x.type!=="slow"&&x.ts>=start&&x.ts<=e.ts).sort((a,b)=>a.ts-b.ts);
        const changes=evidence.filter(x=>x.type==="migrate").length;
        html+='<h2>Latency investigator <small>PID '+fmt(r.pid)+' · TID '+fmt(e.tid)+' · CPU '+cpuLabel(e.cpu)+'</small></h2>'+
            '<div class="big">'+name(e.id,r)+' <span class="red">'+time(d)+'</span></div>'+
            (e.ret<0?'<p class="red">Error return '+fmt(e.ret)+'</p>':'')+
            '<div class="track breakdown">'+parts.map((n,i)=>'<span title="'+labels[i]+' '+fmt(100*n/d)+'%" style="background:'+color(states[i])+';width:'+100*n/d+'%"></span>').join("")+'</div>'+
            '<div class="legend">'+parts.map((n,i)=>'<span>'+dot(states[i])+labels[i]+' '+time(n)+'</span>').join("")+'</div>'+
            '<p><b>'+esc(e.dominant)+'</b> · '+fmt(e.coverage)+'% attributed · '+esc(e.confidence)+' confidence'+
            (e.gap||invalid||skipped?' · incomplete event history':'')+'</p>'+
            '<p>'+fmt(parts[largest]*100/d)+'% '+["was spent executing on a CPU.","was spent ready but waiting for CPU time.","was spent blocked. Scheduler data alone cannot identify the resource.","could not be attributed."][largest]+' '+(changes?fmt(changes)+(changes===1?' migration event':' migration events')+' overlapped this call.':'')+'</p>'+
            (r.mode==="slow"?"<small>Slow mode omits individual scheduler transitions.</small>":"")+
            '<details id="evidence"><summary>Call details · '+evidence.length+' recorded transitions</summary>'+
            '<small>Entry '+fmt(start)+' ns → exit '+fmt(e.ts)+' ns'+(Number.isInteger(e.fd)?' · FD '+e.fd:'')+' · return <span class="'+(e.ret<0?"red":"")+'">'+fmt(e.ret)+'</span></small>'+
            (evidence.length?'<div class="lane"><strong>Entry → exit</strong>'+
            evidence.map((x,i)=>'<button data-marker="'+i+'" title="'+esc(x.type)+' +'+time(x.ts-start)+'" style="background:'+color(x.type)+';left:'+99*(x.ts-start)/d+'%;width:5px"></button>').join("")+
            '</div><p id="marker"><small>Select a marker to inspect the transition.</small></p>'+
            inspectEvents(evidence,start):'<p>No scheduler transitions retained for this call.</p>')+
            (e.stack?.length?'<h3>User-space stack trace <small>stack #'+esc(e.stack_id)+' · '+e.stack.length+' frames</small></h3>'+
            '<div class="scroll"><table><thead><tr><th>#</th><th>Frame</th></tr></thead><tbody>'+
            e.stack.map((f,idx)=>'<tr><td>'+idx+'</td><td>'+esc(f)+'</td></tr>').join("")+'</tbody></table></div>':
            r.stack_failures?'<p><small>User-space stack capture unavailable ('+fmt(r.stack_failures)+' unwind failures; frame pointers may be omitted).</small></p>':'')+
            '</details>';
    } else html+='<h2>Interval latency</h2>'+distribution(r.syscall_duration_histogram);
    $("latency").innerHTML=html+'</article></div>'+(e?'<details class="distribution"><summary>Latency distribution for all '+fmt(r.syscall_count)+' calls</summary>'+distribution(r.syscall_duration_histogram)+'</details>':"");
    $("latency").querySelectorAll("details").forEach(panel=>panel.ontoggle=()=>{
        if(panel.open && panel.isConnected) pause();
    });
    $("latency").querySelectorAll("[data-i]").forEach(b=>b.onclick=()=>{pause();selectedEvent=+b.dataset.i;latency(r)});
    if(e) {
        const start=e.ts-e.duration_ns;
        $("latency").querySelectorAll("[data-marker]").forEach(b=>b.onclick=()=>{
            pause(); const x=evidence[b.dataset.marker];
            $("marker").textContent=x.type+" · CPU "+cpuLabel(x.cpu)+" · +"+time(x.ts-start);
        });
    }
}
function lanes(r) {
    const start=r.end_ns-r.elapsed_ns;
    const span=r.elapsed_ns/zoom, origin=start+(r.elapsed_ns-span)*pan/100;
    const events=(r.events||[]).filter(e=>e.type!=="slow").sort((a,b)=>a.ts-b.ts);
    if(!events.length) return '<p>No scheduling transitions captured. Use trace mode for CPU lanes.</p>';
    const lanes=new Map(), prev=new Map();
    const draw=(key,e,state,end)=>{
        if(end<origin || e.ts>origin+span) return;
        const x=Math.max(0,100*(e.ts-origin)/span);
        const w=Math.min(100,100*(end-origin)/span)-x;
        const title="TID "+e.tid+" · "+e.type+" · CPU "+cpuLabel(e.cpu)+" · +"+time(e.ts-start)+(w?" · "+time(end-e.ts):"");
        const block='<button data-tid="'+Number(e.tid)+'" title="'+esc(title)+'" style="left:'+x+'%;width:'+w+'%;background:'+color(state)+'">'+(w>=6?fmt(e.tid):"")+'</button>';
        lanes.set(key,(lanes.get(key)||"")+block);
    };
    for(const e of events) {
        const key="TID "+e.tid;
        const last=prev.get(e.tid);
        if(e.type==="migrate") {draw(key,e,"unknown",e.ts);continue}
        const state=last?.type==="wakeup"?"runnable":last?.type;
        const capped=(r.throttled||0)+(r.skipped||0);
        const withinBudget=!capped||(Number.isInteger(r.complete_until_ns)&&e.ts<=r.complete_until_ns);
        // Only pair adjacent compatible observations. A lost event or omitted transition can hide a slice.
        if(last&&!r.dropped&&!r.tracking_failures&&withinBudget&&((state==="running"&&["blocked","runnable","thread_exit"].includes(e.type))||
            (state==="blocked"&&e.type==="wakeup")||(state==="runnable"&&e.type==="running"))) {
            draw(key,last,state,e.ts);
            if(state==="running") draw("CPU "+last.cpu,last,state,e.ts);
        }
        draw(key,e,e.type==="wakeup"?"runnable":e.type,e.ts);
        if(e.type==="running") draw("CPU "+e.cpu,e,"running",e.ts);
        prev.set(e.tid,e);
    }
    const keys=Array.from(lanes.keys()).sort((a,b)=>a.localeCompare(b,"en",{numeric:true}));
    const capped=(r.throttled||0)+(r.skipped||0);
    const note=(r.dropped||r.tracking_failures)?'Loss detected, intervals suppressed.':
        capped?'Timeline complete for +'+time((r.complete_until_ns||start)-start)+' ('+fmt(capped)+' transitions omitted after budget; aggregates remain exact).':
        'Bars connect compatible transitions in this interval.';
    return '<div class="row"><button id="minus">−</button><button id="plus">+</button>'+zoom+'× <input aria-label="Pan" id="pan" type="range" min="0" max="100" value="'+pan+'"><small>+'+time(origin-start)+' to +'+time(origin+span-start)+'</small></div>'+
        '<div class="legend">'+Object.keys(colors).map(s=>'<span>'+dot(s)+s+'</span>').join("")+'</div>'+
        '<div class="scroll">'+keys.map(key=>'<div class="lane"><strong>'+esc(key)+'</strong>'+lanes.get(key)+'</div>').join("")+'</div>'+
        '<small>Dark gaps are unobserved, not idle. Markers show retained events. '+note+'</small>';
}
function scheduler(r) {
    const threads=r.threads||[];
    const t=threads.find(t=>t.tid===tid)||threads[0];
    tid=t?.tid;
    const events=(r.events||[]).filter(e=>e.tid===tid).sort((a,b)=>a.ts-b.ts);
    let html='<div class="grid"><article><h2>PID '+esc(r.pid)+' <small>'+threads.length+' observed</small></h2><div class="scroll">'+
        threads.map(x=>'<button class="event '+(tid===x.tid?"active":"")+'" data-tid="'+Number(x.tid)+'">'+dot(x.state)+' TID '+esc(x.tid)+' <small>'+esc(x.state)+'</small><b>'+(x.state==="running"?"CPU "+cpuLabel(x.cpu):"")+'</b></button>').join("")+'</div>';
    if(!threads.length) html+='<p>Thread snapshots unavailable.</p>';
    html+='</article><article><h2>Execution lanes <small>Observed CPUs</small></h2>'+lanes(r)+'</article></div>';
    if(r.runnable_delay_histogram_us && r.off_cpu_histogram_us)
        html+='<article><h2>Scheduler waits</h2><h3>Runnable · '+fmt(r.runnable_delay_ms)+' ms</h3>'+distribution(r.runnable_delay_histogram_us)+
            '<h3>Off CPU · '+fmt(r.off_cpu_time_ms)+' ms</h3>'+distribution(r.off_cpu_histogram_us)+'</article>';
    if(t) {
        html+='<article><h2>Thread '+esc(tid)+' <small>Cumulative</small></h2><div class="legend">'+
            [dot("running")+"On CPU "+time(t.run_ns),dot("runnable")+"Runnable "+time(t.ready_ns),dot("blocked")+"Blocked "+time(t.blocked_ns),
             fmt(t.switches)+" switches",fmt(t.migrations)+" migrations",fmt(t.errors)+" errors"].map(s=>'<span>'+s+'</span>').join("")+'</div>'+
            '<h3>Recent slow calls</h3>'+slowList(events.filter(e=>e.type==="slow"),r)+
            '<h3>Interval events</h3>'+inspectEvents(events,r.end_ns-r.elapsed_ns)+'</article>';
    }
    $("threads").innerHTML=html;
    $("threads").querySelectorAll("[data-tid]").forEach(b=>b.onclick=()=>{
        pause();tid=+b.dataset.tid;scheduler(r);
    });
    if($("plus")) {
        $("plus").onclick=()=>{pause();zoom=Math.min(4096,zoom*2);scheduler(r)};
        $("minus").onclick=()=>{pause();zoom=Math.max(1,zoom/2);scheduler(r)};
        $("pan").onchange=()=>{pause();pan=+$("pan").value;scheduler(r)};
    }
}
function slowList(items,r) {
    if(!items.length) return "<small>No retained slow calls.</small>";
    return '<div class="row">'+items.slice(-12).reverse().map(e=>
        '<button data-event="'+(r.events||[]).filter(x=>x.type==="slow").sort((a,b)=>b.duration_ns-a.duration_ns).indexOf(e)+'">'+
        name(e.id,r)+' · T'+esc(e.tid)+' · '+time(e.duration_ns)+'</button>').join("")+'</div>';
}
document.addEventListener("click",ev=>{
    const button=ev.target.closest("[data-event]");
    if(button) {pause();selectedEvent=+button.dataset.event;document.querySelector("nav button").click()}
});
function explorer(r) {
    const io=(label,key)=>tile(label+" · "+fmt(r[key+"_ops"])+" ops",fmt(r[key+"_bytes"])+" B",x=>x[key+"_bytes"],"red");
    $("resources").innerHTML=r.read_ops==null?"":
        tile("Page faults · minor / major",fmt(r.minor_faults)+" / "+fmt(r.major_faults),x=>x.minor_faults,"red")+
        tile("RSS estimate",r.rss_estimate_bytes?fmt(r.rss_estimate_bytes/1048576)+" MiB":"—",x=>x.rss_estimate_bytes,"red")+
        io("Read","read")+io("Write","write");
    const filter=$("filter").value.trim().toLowerCase();
    const cols={name:"Syscall",count:"Calls",errors:"Errors",bytes:"Bytes",mean:"Mean",p50:"p50",p95:"p95",p99:"p99",p999:"p99.9",max_ns:"Peak"};
    const items=(r.calls||[]).filter(c=>(c.name+" "+c.id).toLowerCase().includes(filter));
    const key=(c,k)=>k==="mean"?c.total_ns/Math.max(1,c.timed_count??c.count):k.startsWith("p")?quantile(c.hist,+("0."+k.slice(1))):c[k];
    items.sort((a,b)=>dir*(sort==="name"?String(a.name).localeCompare(b.name):key(a,sort)-key(b,sort)));
    const selected=items.find(c=>c.id===selectedCall)||items[0];
    selectedCall=selected?.id;
    let html='<article><div class="scroll"><table><thead><tr>'+Object.entries(cols).map(([k,v])=>
        '<th data-key="'+k+'">'+v+(sort===k?(dir===1?" ↑":" ↓"):"")+'</th>').join("")+'</tr></thead><tbody>'+
        items.map((c,i)=>'<tr data-i="'+i+'" class="'+(c===selected?"active":"")+'"><td>'+esc(c.name)+' <small>#'+esc(c.id)+'</small></td><td>'+
            fmt(c.count)+'</td><td>'+fmt(c.errors)+'</td><td>'+fmt(c.bytes)+'</td><td>'+time(c.total_ns/Math.max(1,c.timed_count??c.count))+'</td>'+
            [.5,.95,.99,.999].map(q=>'<td>'+range(c.hist,q)+'</td>').join("")+'<td>'+time(c.max_ns)+'</td></tr>').join("")+
        '</tbody></table></div>';
    if(!selected) html+='<p>No matching per-syscall records.</p>'+distribution(r.syscall_duration_histogram);
    html+='</article>';
    if(selected) {
        const labels=selected.hist.map((_,i)=>i===31?"≥"+time(2**i):time(i===0?0:2**i)+"–<"+time(2**(i+1)));
        html+='<article><h2>'+esc(selected.name)+' · latency distribution</h2>'+distribution(selected.hist,labels)+
            '<h3>Recent slow calls</h3>'+slowList((r.events||[]).filter(e=>e.type==="slow"&&e.id===selected.id),r)+'</article>';
    }
    $("calls").innerHTML=html;
    $("calls").querySelectorAll("[data-key]").forEach(th=>th.onclick=()=>{
        dir=sort===th.dataset.key?-dir:-1;sort=th.dataset.key;explorer(r);
    });
    $("calls").querySelectorAll("[data-i]").forEach(tr=>tr.onclick=()=>{
        pause();selectedCall=items[tr.dataset.i].id;explorer(r);
    });
}
function comparison() {
    const max=Math.max(1,...files.map(f=>f.count*1e9/(f.elapsed||1)));
    $("ipc").innerHTML='<article><h2>Full captures · syscall rate</h2><p>Compare the same workload and role across transports. Rates describe system calls, not application messages.</p>'+
        '<table><tr><th>Capture</th><th>Time</th><th>Calls/s</th><th></th><th>Errors</th><th>p99 bucket</th></tr>'+
        files.map((f,i)=>'<tr data-i="'+i+'"><td>'+esc(f.name.replace("-shm-"," / Shared memory / ").replace("-unix-"," / UNIX / ").replace("-net-"," / TCP / "))+
        '</td><td>'+time(f.elapsed)+'</td><td>'+fmt(f.count*1e9/f.elapsed)+'</td><td style="width:28%"><div class="track"><span style="background:var(--red);width:'+100*f.count*1e9/(f.elapsed||1)/max+'%"></span></div></td><td>'+fmt(f.errors)+'</td><td>'+range(f.hist,.99)+'</td></tr>').join("")+
        '</table></article>'+files.map(f=>'<article><h2>'+esc(f.name)+' <small>'+fmt(f.samples)+' samples</small></h2>'+distribution(f.hist)+'</article>').join("");
    $("ipc").querySelectorAll("tr[data-i]").forEach(tr=>tr.onclick=()=>{
        $("source").value=tr.dataset.i;$("source").onchange();document.querySelector("nav button").click();
    });
}
function render() {
    const r=rows[pos];
    $("play").textContent=playing?"Pause":live?"Resume":"Play";
    $("seek").max=Math.max(0,rows.length-1);
    $("seek").value=pos;
    $("status").textContent=(r?.mode==="synthetic"?"SYNTHETIC · ":"")+(live?"Live":"Replay")+(playing?"":" · paused");
    $("stamp").textContent=r?new Date(r.timestamp*1000).toLocaleTimeString()+" · "+(seq-rows.length+pos+1)+"/"+seq:"";
    const level=r?.latency||{};
    document.body.dataset.severity=level.severity||"unavailable";
    document.body.style.setProperty("--level",shade(level.color));
    document.body.style.setProperty("--wash",hex.test(level.wash)?level.wash:"#efe5d6");
    $("status").title=level.metric?level.metric+" "+time(level.value_ns)+(level.basis?" · "+level.basis:""):"No latency measurement";
    if(r) $("status").textContent+=" · "+(level.severity||"unavailable")+(level.basis?" · "+level.basis:"");
    const feed=r?.feed;
    $("feed").hidden=!feed;
    if(feed) {
        $("feed").innerHTML='<strong>10k example · UNIX socket</strong><span>Delivery p99 <b>'+time(feed.p99_ns)+'</b></span>'+
            '<span>Median <b>'+time(feed.median_ns)+'</b></span><span>Latest <b>'+esc(feed.symbol)+' '+fmt(feed.price)+'</b></span>'+
            '<span>'+fmt(feed.row)+' / '+fmt(feed.rows)+' · Pass '+fmt(feed.pass)+'</span>'+
            '<small>Delivery measures send to receipt. The recvfrom times below include waiting for the producer.</small>';
    }
    if(!r) {
        $("identity").textContent=(live?"Waiting for data":"No samples")+" · "+invalid+" invalid lines";
        $("metrics").innerHTML="";
        for(const id of ["latency","threads","calls"]) $(id).innerHTML="";
        if(tab===3) comparison();
        return;
    }
    const active=r.threads?.filter(t=>t.state!=="exited");
    const losses=(r.dropped||0)+(r.tracking_failures||0);
    const capped=(r.throttled||0)+(r.skipped||0);
    const slowOmitted=Math.max(0,(r.slow_received||0)-(r.slow_retained||0));
    const countLabel=(value,label,alert=false)=>Number.isFinite(value)
        ? '<small class="'+(alert&&value?"red":"")+'">'+fmt(value)+' '+label+'</small>' : "";
    $("identity").innerHTML='<strong>PID '+esc(r.pid)+'</strong>'+
        (r.mode==="synthetic"?"":'<small>'+esc(r.mode||"baseline")+(r.sample_every>1?" · 1/"+r.sample_every+" timed":"")+'</small>')+
        countLabel(active?.length,"active threads")+
        countLabel(r.slow_count,r.slow_count===1?"slow call":"slow calls",true)+
        countLabel(r.syscall_errors,r.syscall_errors===1?"error":"errors",true)+
        (tab===1?countLabel(r.context_switches,"switches")+countLabel(r.cpu_migrations,"migrations"):"")+
        (losses||tab===1?countLabel(r.dropped,"dropped",true)+countLabel(r.tracking_failures,"tracking failures",true):"")+
        (capped?'<small class="amber">'+fmt(capped)+' transitions capped</small>':"")+
        (slowOmitted?'<small class="amber">top '+fmt(r.slow_retained)+'/'+fmt(r.slow_received)+' slow kept</small>':"")+
        (skipped||invalid?'<small class="amber">'+skipped+' evicted · '+invalid+' invalid</small>':'')+
        (compact&&active?active.slice(0,8).map(t=>'<small>'+dot(t.state)+esc(t.tid)+' '+esc(t.state)+'</small>').join(""):"");
    $("metrics").innerHTML=tile("CPU usage",Number.isFinite(r.cpu_percent)?fmt(r.cpu_percent)+"%":"—",x=>x.cpu_percent,"mint")+
        tile("Syscalls / s",fmt(Math.round(rate(r))),rate,"blue")+tile("Mean latency",time(mean(r)),mean,"blue")+
        tile("p99 range",range(merged(r),.99),tail,"amber",x=>x.latency?.tail);
    $("metrics").querySelectorAll("svg").forEach(svg=>svg.onclick=e=>{
        const n=Math.min(pos+1,90);
        const x=(e.clientX-svg.getBoundingClientRect().left)/svg.getBoundingClientRect().width;
        go(pos+1-n+Math.min(n-1,Math.floor(x*n)));
    });
    if(!compact) [latency,scheduler,explorer,comparison,pair][tab](r);
}
// Serialize rapid seek/play clicks so an older request cannot win the race.
let publishing=Promise.resolve(), pending=0, generation=0;
function publish(){
    if(!rows.length) return;
    const body=JSON.stringify({source,paused:!playing,selected:live&&playing?null:seq-rows.length+pos+1});
    pending++; generation++;
    publishing=publishing.then(async()=>{
        const response=await fetch("/cursor",{method:"POST",headers:{"X-Observer":"1"},body});
        if(!response.ok) throw Error("Overlay sync failed. Restart eBPF Latency Observer or select a newer sample.");
    }).catch(failure).finally(()=>pending--);
}
async function followCursor(){
    if(pending || !live) return;
    const version=generation, index=source;
    const cursor=await load("/cursor?source="+index);
    if(version!==generation || index!==source) return;
    if(cursor.paused){
        const i=cursor.selected-seq+rows.length-1;
        if(i>=rows.length) {await poll(true);return}
        if(playing || (i>=0 && pos!==i)){
            playing=false;pos=Math.max(0,i);selectedEvent=null;render();
        }
    }else if(!playing){playing=true;await poll(true)}
}
function pause() {
    playing=false;publish();
    $("play").textContent=live?"Resume":"Play";
    if(!$("status").textContent.includes("paused")) $("status").textContent+=" · paused";
}
function go(i) {
    pos=i;pause();selectedEvent=null;render();
}
async function load(url) {
    const result=await fetch(url);
    if(!result.ok) throw Error("HTTP "+result.status);
    return result.json();
}
async function poll(force=false) {
    if(busy) return;
    busy=true;
    const index=source;
    try {
        const data=await load("/data?source="+index+"&after="+seq);
        if(index!==source) return;
        if(live&&tab===3) files=(await load("/sources")).files;
        if(index!==source || (live && !playing && rows.length && !force)) return;
        if(data.finished) {live=playing=false;files=(await load("/sources")).files;if(index!==source)return}
        seq=data.seq;skipped+=data.skipped;invalid=data.invalid;
        rows=rows.concat(data.samples).slice(-data.retained);
        pos=Math.max(0,rows.length-1);selectedEvent=null;
        render();
    } finally {busy=false; if(index!==source) poll().catch(failure)}
}
function failure(e) {
    $("status").textContent="Viewer error · "+e.message;
    console.error(e);
}
async function tick() {
    try {
        if(live&&!document.hidden) await followCursor();
        if(playing&&live&&!document.hidden) await poll();
        else if(playing&&!live&&pos<rows.length-1) {
            pos++;selectedEvent=null;
            if(pos===rows.length-1) pause();else publish();
            render();
        }
    } catch(e) {failure(e)}
    setTimeout(tick,+$("refresh").value);
}
$("source").onchange=()=>{
    source=+$("source").value; seq=pos=invalid=skipped=0;rows=[];
    selectedCall=tid=selectedEvent=null;playing=live;
    poll().catch(failure);
};
$("seek").oninput=()=>go(+$("seek").value);
$("last").onclick=()=>live?poll(true).then(publish).catch(failure):go(Math.max(0,rows.length-1));
$("play").onclick=()=>{
    if(playing) return pause();
    if(live) {playing=true;publish();poll().catch(failure)}
    else if(rows.length>1) {
        if(pos===rows.length-1) pos=0;
        selectedEvent=null;playing=true;publish();render();
    }
};
$("filter").oninput=()=>{if(rows[pos]) explorer(rows[pos])};
$("mini").onclick=async()=>{
    const url="/overlay.html?source="+source;
    if("documentPictureInPicture" in window){
        try {
            const panel=await window.documentPictureInPicture.requestWindow({width:300,height:375});
            const frame=panel.document.createElement("iframe");
            frame.src=url;
            frame.style="position:fixed;inset:0;width:100%;height:100%;border:0";
            panel.document.body.append(frame);
            return;
        } catch { /* Standard popup for browsers without picture-in-picture permission. */ }
    }
    const left=(screen.availLeft||0)+screen.availWidth-330;
    const top=(screen.availTop||0)+60;
    const popup=window.open(url,"ObserverOverlay","popup,width=300,height=375,left="+left+",top="+top);
    if(!popup) location.href=url;
};
document.querySelectorAll("nav button").forEach((b,i)=>b.onclick=()=>{
    tab=i;
    document.querySelectorAll("nav button").forEach((btn,j)=>btn.classList.toggle("active",i===j));
    document.querySelectorAll("section").forEach((s,j)=>s.hidden=i!==j);
    render();
});
async function start() {
    const data=await load("/sources");
    $("pairTab").hidden=!data.paired;
    files=data.files;live=playing=data.live;
    files.forEach((f,i)=>$("source").add(new Option(f.name,i)));
    const initial=Number(new URLSearchParams(location.search).get("source"));
    if(files[initial]) source=initial;
    $("source").value=source;
    await poll();
    await followCursor();
    setTimeout(tick,+$("refresh").value);
}
start().catch(failure);

let requestId=0;
async function pair(r) {
    const id=++requestId;
    try {
        const tracks=await load("/pair");
        if(id!==requestId||tab!==4) return;
        const end=r.end_ns;
        const points=tracks.flatMap(t=>t.points.filter(p=>p.end_ns-p.elapsed_ns<end)
            .map(p=>({...p,role:t.name.includes("producer")?"Producer":"Consumer"})));
        if(!points.length) {$("pair").textContent="Waiting for both traces";return}
        const origin=Math.min(...points.map(p=>p.end_ns-p.elapsed_ns));
        const span=Math.max(...points.map(p=>p.end_ns))-origin;
        const windows=points.sort((a,b)=>b.end_ns-a.end_ns).slice(0,60);
        $("pair").innerHTML='<article><h2>Shared monotonic clock <small>'+time(span)+' · intervals starting before the cursor</small></h2>'+
            ["Producer","Consumer"].map(role=>'<div class="lane"><strong>'+role+'</strong>'+
                points.filter(p=>p.role===role).map(p=>'<button title="'+esc(role+" · "+fmt(p.rate)+" calls/s · "+fmt(p.blocked_ms)+" ms blocked")+
                    '" style="left:'+100*(p.end_ns-p.elapsed_ns-origin)/span+'%;width:'+100*p.elapsed_ns/span+
                    '%;background:var(--'+(p.dropped?"red":p.blocked_ms?"amber":"blue")+')"></button>').join("")+'</div>').join("")+
            '<p><small>Blue · sampled interval &nbsp; Amber · blocking recorded &nbsp; Red · events lost. Overlap does not establish message delivery.</small></p>'+
            '<div class="scroll"><table><thead><tr><th>Role / PID</th><th>End offset</th><th>CPU %</th><th>Calls/s</th><th>States</th><th>Switches</th><th>Ready ms</th><th>Blocked ms</th><th>Slow</th><th>I/O and waits</th></tr></thead><tbody>'+
            windows.map(p=>'<tr>'+[p.role+" "+p.pid,time(p.end_ns-origin),fmt(p.cpu_percent),fmt(p.rate),p.states.join(", "),fmt(p.context_switches),fmt(p.runnable_delay_ms),fmt(p.blocked_ms),fmt(p.slow_count),p.io.join(", ")||"—"].map(x=>'<td>'+esc(x)+'</td>').join("")+'</tr>').join("")+'</tbody></table></div></article>';
    } catch(e) {failure(e)}
}
