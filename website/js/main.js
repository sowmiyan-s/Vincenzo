(function(){
'use strict';
var R=document.documentElement,$=function(i){return document.getElementById(i)};
var darkEl=document.querySelector('.dark'),eyesEl=document.querySelector('.eyes'),gazeEl=$('eyeGaze');
var reduce=matchMedia('(prefers-reduced-motion:reduce)').matches;
function pad(n){return(n<10?'0':'')+n}
/* torch follows pointer / tap, drifts when idle */
var torchR=innerWidth<=760?190:260,still=true,idle=0,stalkT=0,stalkMsgs=['Don\'t move.','I can hear you breathing.','It is right behind you.'];
function aim(x,y){if(darkEl){darkEl.style.setProperty('--x',x+'px');darkEl.style.setProperty('--y',y+'px');if(still)darkEl.style.setProperty('--r',torchR+'px')}if(!reduce){if(eyesEl){eyesEl.style.setProperty('--ex',((x/innerWidth-.5)*18).toFixed(1)+'px');eyesEl.style.setProperty('--ey',((y/innerHeight-.5)*14).toFixed(1)+'px')}if(gazeEl)gazeEl.setAttribute('transform','translate('+((x/innerWidth-.5)*14).toFixed(1)+' '+((y/innerHeight-.5)*8).toFixed(1)+')')}still=false;clearTimeout(idle);clearTimeout(stalkT);var st=$('stalker');if(st)st.classList.remove('show');idle=setTimeout(function(){still=true;stalkT=setTimeout(function(){if(still&&!reduce&&$('gate').classList.contains('gone')&&st){st.textContent=stalkMsgs[Math.floor(Math.random()*stalkMsgs.length)];st.classList.add('show');if(darkEl)darkEl.style.setProperty('--r','130px')}},5500)},2500)}
addEventListener('scroll',function(){if(reduce||!darkEl)return;var base=innerWidth<=760?190:260,p=Math.min(1,scrollY/Math.max(1,document.body.scrollHeight-innerHeight));torchR=Math.round(base-p*95);darkEl.style.setProperty('--r',torchR+'px');R.style.setProperty('--p',p.toFixed(3));if(p>.35&&!morphed){morphed=true;document.querySelectorAll('.morph').forEach(function(m,idx){setTimeout(function(){if(m.dataset.alt){m.textContent=m.dataset.alt;m.classList.add('flipped')}},800+idx*1600)})}},{passive:true});
addEventListener('pointermove',function(e){aim(e.clientX,e.clientY)},{passive:true});
addEventListener('pointerdown',function(e){aim(e.clientX,e.clientY)},{passive:true});
(function wander(t){if(still&&!reduce&&!document.hidden&&darkEl){darkEl.style.setProperty('--x',(innerWidth*.5+Math.sin(t/1900)*innerWidth*.3)+'px');darkEl.style.setProperty('--y',(innerHeight*.45+Math.cos(t/1300)*innerHeight*.25)+'px')}requestAnimationFrame(wander)})(0);
var morphed=false,t0=Date.now(),tcGlitch=['BE:HI:ND','00:--:--','IT:SE:ES'];
setInterval(function(){if(document.hidden)return;if(!reduce&&Math.random()<.04){$('tc').textContent=tcGlitch[Math.floor(Math.random()*tcGlitch.length)];return}var s=Math.floor((Date.now()-t0)/1000);$('tc').textContent=pad(Math.floor(s/3600))+':'+pad(Math.floor(s/60)%60)+':'+pad(s%60)},1000);
/* sound: all synthesised in the browser */
var ac,master,on=false,beatT=0,evT=0,suspendT=0,noiseBuf,humG;
function noise(){if(!noiseBuf){noiseBuf=ac.createBuffer(1,ac.sampleRate*3,ac.sampleRate);var d=noiseBuf.getChannelData(0);for(var i=0;i<d.length;i++)d[i]=Math.random()*2-1}var s=ac.createBufferSource();s.buffer=noiseBuf;s.loop=true;return s}
function env(g,t,a,peak,rel){g.gain.cancelScheduledValues(t);g.gain.setValueAtTime(0.0001,t);g.gain.exponentialRampToValueAtTime(peak,t+a);g.gain.exponentialRampToValueAtTime(0.0001,t+a+rel)}
function pan(){var p=ac.createStereoPanner?ac.createStereoPanner():null;if(p){p.pan.value=Math.random()*2-1;p.connect(master);return p}return master}
function tone(f0,f1,t,a,peak,rel,type,out){var o=ac.createOscillator(),g=ac.createGain();o.type=type||'sine';o.frequency.setValueAtTime(f0,t);o.frequency.exponentialRampToValueAtTime(f1,t+a+rel);o.connect(g);g.connect(out||master);env(g,t,a,peak,rel);o.start(t);o.stop(t+a+rel+.05)}
function wash(type,f,q,t,a,peak,rel,out){var n=noise(),b=ac.createBiquadFilter(),g=ac.createGain();b.type=type;b.frequency.value=f;b.Q.value=q;n.connect(b);b.connect(g);g.connect(out||master);env(g,t,a,peak,rel);n.start(t);n.stop(t+a+rel+.1)}
function drone(){[19,38,55,55.7,82.6].forEach(function(f,i){var o=ac.createOscillator(),lp=ac.createBiquadFilter(),g=ac.createGain(),l=ac.createOscillator(),lg=ac.createGain();o.type=i<2?'sine':(i<4?'sawtooth':'sine');o.frequency.value=f;lp.type='lowpass';lp.frequency.value=i<2?90:170;g.gain.value=i<2?.06:(i<4?.05:.07);l.frequency.value=.07+i*.04;lg.gain.value=70;l.connect(lg);lg.connect(lp.frequency);o.connect(lp);lp.connect(g);g.connect(master);o.start();l.start()})}
function thump(t,v){tone(70,34,t,.01,v,.22)}
function beat(){if(!on)return;var p=Math.min(1,scrollY/Math.max(1,document.body.scrollHeight-innerHeight)),t=ac.currentTime;thump(t,.55);thump(t+.2,.35);if(!still&&!reduce&&darkEl){darkEl.style.setProperty('--r',Math.max(90,torchR-14)+'px');setTimeout(function(){if(!still&&darkEl)darkEl.style.setProperty('--r',torchR+'px')},140)}beatT=setTimeout(beat,1100-p*450)}
function creak(){var t=ac.currentTime,n=noise(),b=ac.createBiquadFilter(),g=ac.createGain();b.type='bandpass';b.Q.value=14;b.frequency.setValueAtTime(260+Math.random()*200,t);b.frequency.exponentialRampToValueAtTime(700+Math.random()*500,t+1.4);n.connect(b);b.connect(g);g.connect(master);env(g,t,.3,.1,1.2);n.start(t);n.stop(t+1.8)}
function knock(){var t=ac.currentTime,out=pan();[0,.38,.62].forEach(function(d){tone(120,48,t+d,.005,.5,.14,'sine',out)})}
function whisper(){var t=ac.currentTime,n=noise(),b=ac.createBiquadFilter(),g=ac.createGain();b.type='bandpass';b.Q.value=2.5;b.frequency.setValueAtTime(2200,t);b.frequency.linearRampToValueAtTime(3400,t+1.4);b.frequency.linearRampToValueAtTime(1800,t+2.8);n.connect(b);b.connect(g);g.connect(pan());env(g,t,1.3,.12,1.6);n.start(t);n.stop(t+3.2)}
function scrape(){var t=ac.currentTime,n=noise(),b=ac.createBiquadFilter(),g=ac.createGain();b.type='highpass';b.frequency.value=3000;n.connect(b);b.connect(g);g.connect(pan());g.gain.setValueAtTime(0.0001,t);for(var i=0;i<6;i++){g.gain.linearRampToValueAtTime(.05+Math.random()*.05,t+i*.18+.09);g.gain.linearRampToValueAtTime(.005,t+i*.18+.17)}g.gain.linearRampToValueAtTime(.0001,t+1.2);n.start(t);n.stop(t+1.3)}
function steps(){var t=ac.currentTime,out=pan();for(var i=0;i<6;i++)tone(95,45,t+i*(.55+Math.random()*.08),.01,.22,.16,'sine',out)}
function door(){var t=ac.currentTime;wash('lowpass',700,.7,t,.005,.5,1.2);tone(70,30,t,.005,.9,.5)}
function breath(){var t=ac.currentTime;wash('bandpass',520,1,t,1.6,.1,1.8,pan())}
function tap(){var t=ac.currentTime;[0,.14,.3].forEach(function(d){tone(1900,1500,t+d,.002,.12,.04)})}
function stinger(){var t=ac.currentTime;thump(t,1);[622,659,1244].forEach(function(f){tone(f,f*1.6,t,.02,.07,.6,'sawtooth')})}
function makeReverb(){var len=Math.floor(ac.sampleRate*1.4),buf=ac.createBuffer(2,len,ac.sampleRate);for(var c=0;c<2;c++){var d=buf.getChannelData(c);for(var i=0;i<len;i++)d[i]=(Math.random()*2-1)*Math.pow(1-i/len,2.6)}var cv=ac.createConvolver(),lp=ac.createBiquadFilter(),wg=ac.createGain();cv.buffer=buf;lp.type='lowpass';lp.frequency.value=1200;wg.gain.value=.38;cv.connect(lp);lp.connect(wg);wg.connect(ac.destination);return cv}
function drip(){var t=ac.currentTime;tone(920+Math.random()*240,1480,t,.004,.07,.13,'sine',pan())}
function staticBurst(){if(!ac||!on)return;var t=ac.currentTime;wash('bandpass',2400,1.2,t,.003,.08,.07,pan())}
function keys(vol){if(!ac||!on)return;var t=ac.currentTime,out=pan(),v=vol||.06;[0,.11,.24,.68,.79].forEach(function(d){[2900,4350,6100].forEach(function(f){tone(f,f*.96,t+d,.002,v,.05,'sine',out)})})}
function intercom(){if(!ac||!on)return;var t=ac.currentTime;tone(1800,1200,t,.002,.08,.03,'square');wash('bandpass',1300,2.2,t+.05,.05,.09,1.1);tone(660,658,t+.15,.02,.04,.35,'sine');tone(523,520,t+.52,.02,.04,.45,'sine')}
function ghostTone(){if(!ac||!on)return;var t=ac.currentTime,out=pan();[880,886,1320].forEach(function(f){tone(f,f*.992,t,.08,.025,2.2,'sine',out)})}
var readings=[
['assets/audio/v1.mp3',"You didn't open this by accident. Something in the room already knows your name."],
['assets/audio/v2.mp3',"Seven doors behind one glass. Keep your hands on the keys, and don't look at the reflection."],
['assets/audio/v3.mp3',"When the screen goes quiet, it isn't sleeping. It's just waiting for you to blink."],
['assets/audio/v4.mp3',"You wanted something that stays out of sight. You never asked what else hides there."],
['assets/audio/v5.mp3',"Turn off the light if you hear the keys. It only follows what it can see."],
['assets/audio/v6.mp3',"It remembers every question you were afraid to ask out loud."]
],ri=0,readT=0,voiceEl=null;
function speak(src){if(!on)return;try{if(voiceEl){voiceEl.pause();voiceEl.currentTime=0}voiceEl=new Audio(src);voiceEl.volume=.75;voiceEl.play().catch(function(){})}catch(e){}}
function scheduleReading(delay){clearTimeout(readT);readT=setTimeout(function(){if(on&&!document.hidden&&$('gate')&&$('gate').classList.contains('gone')){var item=readings[ri++%readings.length];speak(item[0]);sayStalker(item[1],5200)}scheduleReading()},delay||(26000+Math.random()*16000))}
function events(){if(!on)return;[creak,knock,whisper,scrape,steps,door,breath,tap,drip,keys,intercom,ghostTone][Math.floor(Math.random()*12)]();evT=setTimeout(events,7000+Math.random()*11000)}
function setSound(v){on=v;$('snd').setAttribute('aria-pressed',v);$('snd').setAttribute('aria-label','Sound: '+(v?'on':'off'));
clearTimeout(suspendT);
if(v){if(!ac){ac=new(window.AudioContext||window.webkitAudioContext)();master=ac.createGain();master.gain.value=0;master.connect(ac.destination);master.connect(makeReverb());drone()}ac.resume();master.gain.cancelScheduledValues(ac.currentTime);master.gain.linearRampToValueAtTime(.9,ac.currentTime+3);clearTimeout(beatT);clearTimeout(evT);beat();evT=setTimeout(events,4000);scheduleReading(8500);if(lit)hum(true)}
else if(ac){clearTimeout(beatT);clearTimeout(evT);clearTimeout(readT);if(voiceEl){voiceEl.pause();voiceEl.currentTime=0}master.gain.cancelScheduledValues(ac.currentTime);master.gain.linearRampToValueAtTime(0,ac.currentTime+.4);suspendT=setTimeout(function(){if(!on&&ac&&ac.state==='running')ac.suspend()},450)}}
$('snd').addEventListener('click',function(){var next=!on;if(!next)clunk();setSound(next);if(next)clunk()});
var gate=$('gate'),enterSound=$('enterSound'),enterQuiet=$('enterQuiet');
if(gate&&!gate.classList.contains('gone')&&enterSound){enterSound.focus();gate.addEventListener('keydown',function(e){if(e.key!=='Tab')return;if(e.shiftKey&&document.activeElement===enterSound){e.preventDefault();enterQuiet.focus()}else if(!e.shiftKey&&document.activeElement===enterQuiet){e.preventDefault();enterSound.focus()}})}
function enter(s){if(gate)gate.classList.add('gone');if(s)setSound(true);if($('snd'))$('snd').focus()}
enterSound.addEventListener('click',function(){enter(true)});enterQuiet.addEventListener('click',function(){enter(false)});
/* old-apartment light switch: relay clunk, slow flicker-on, mains hum, random flickers and the odd power cut */
var lit=false,fl=[],rt=0;
function dk(v){R.style.setProperty('--dk',v)}
function seq(steps){steps.forEach(function(s){fl.push(setTimeout(function(){dk(s[1])},s[0]))})}
function clearFl(){fl.forEach(clearTimeout);fl=[]}
function hum(v){if(!ac)return;if(!humG){var o=ac.createOscillator(),f=ac.createBiquadFilter();humG=ac.createGain();o.type='sawtooth';o.frequency.value=120;f.type='bandpass';f.frequency.value=260;f.Q.value=1.4;humG.gain.value=0;o.connect(f);f.connect(humG);humG.connect(master);o.start()}humG.gain.setTargetAtTime(v?.04:0,ac.currentTime,.05)}
function clunk(){if(!ac||!on)return;var t=ac.currentTime;tone(900,140,t,.002,.25,.05,'square');tone(180,60,t+.02,.004,.3,.08)}
function flickerLater(){clearTimeout(rt);rt=setTimeout(function(){if(!lit)return;
if(!reduce){if(Math.random()<.2){seq([[0,1],[900,.14]]);if(ac&&on)tone(300,90,ac.currentTime+.9,.003,.2,.06,'square')}else seq([[0,.5],[130,.14],[480,.6],[620,.14]]);if(ac&&on)wash('bandpass',100,2,ac.currentTime,.01,.2,.4)}
flickerLater()},9000+Math.random()*12000)}
$('lamp').addEventListener('click',function(){clearFl();clearTimeout(rt);lit=!lit;this.setAttribute('aria-pressed',lit);clunk();
if(lit){if(reduce)dk(.14);else if(Math.random()<.25){seq([[80,.3],[160,.95],[240,.22],[420,.92],[850,1]]);if(ac&&on){master.gain.setTargetAtTime(.0001,ac.currentTime+.85,.02);setTimeout(function(){if(on&&ac){master.gain.setTargetAtTime(.9,ac.currentTime,.25);door()}},1150)}lit=false;this.setAttribute('aria-pressed',false)}else seq([[60,.45],[120,.92],[190,.28],[280,.95],[380,.18],[520,.75],[640,.14]]);setTimeout(function(){if(lit&&ac&&on)hum(true)},300);flickerLater()}
else{hum(false);if(reduce)dk(1);else{dk(.6);fl.push(setTimeout(function(){dk(1)},110))}}});
/* one jump scare, once, only if sound is on — brief dead silence before impact */
var scared=false;new IntersectionObserver(function(es){es.forEach(function(e){if(e.isIntersecting&&!scared&&on){scared=true;master.gain.setTargetAtTime(.0001,ac.currentTime,.02);setTimeout(function(){if(!on||!ac)return;master.gain.setValueAtTime(.95,ac.currentTime);stinger();$('watcher').classList.add('flash');var stmp=$('stamp');if(stmp&&stmp.dataset.alt)stmp.textContent=stmp.dataset.alt;if(!reduce){document.body.classList.add('jolt');setTimeout(function(){document.body.classList.remove('jolt')},300)}},350)}})},{threshold:.6}).observe($('watcher'));
/* rare subliminal flash, ghost silhouette, erratic sputter & sudden surprises */
var subMsgs=['IT SEES YOU','BEHIND YOU','DO NOT TURN AROUND','STILL RUNNING','WHY ARE YOU STILL HERE','IT IS CLOSER'];
function flashTear(){var vt=$('vhsTear');if(!vt||reduce)return;vt.style.setProperty('--ty',(15+Math.random()*65).toFixed(0)+'vh');vt.style.setProperty('--tx',((Math.random()*36)-18).toFixed(0)+'px');vt.classList.add('on');staticBurst();var hs=$('hudStat');if(hs){hs.textContent=Math.random()<.5?'SIGNAL LOST':'LOW BATT';setTimeout(function(){hs.textContent='GAIN +18dB'},320)}setTimeout(function(){vt.classList.remove('on')},90+Math.random()*80)}
function crackFlash(){var gc=$('glassCrack');if(!gc)return;gc.classList.add('flash');setTimeout(function(){gc.classList.remove('flash')},260)}
function sayStalker(msg,ms){var st=$('stalker');if(!st)return;st.textContent=msg;st.classList.add('show');setTimeout(function(){st.classList.remove('show')},ms||2600)}
if(!reduce){
setInterval(function(){if(document.hidden||$('gate')&&!$('gate').classList.contains('gone'))return;
if(Math.random()<.28&&darkEl){darkEl.style.setProperty('--r','105px');setTimeout(function(){darkEl.style.setProperty('--r',still?'130px':torchR+'px')},110+Math.random()*140)}
if(Math.random()<.25)flashTear();
var ghostImgs=['assets/smile.png','assets/eyes.jpg','assets/watcher.jpg','assets/scream.jpg','assets/scary-eye.gif'];
if(Math.random()<.2){var gf=$('ghostFlash');if(gf){gf.style.backgroundImage='url('+ghostImgs[Math.floor(Math.random()*ghostImgs.length)]+')';gf.classList.add('on');setTimeout(function(){gf.classList.remove('on')},75)}}
if(Math.random()<.16){var el=$('subliminal');if(el){el.textContent=subMsgs[Math.floor(Math.random()*subMsgs.length)];el.classList.add('show');if(ac&&on)wash('bandpass',1800,3,ac.currentTime,.005,.18,.35);setTimeout(function(){el.classList.remove('show')},Math.random()<.4?180:1400)}}
if(Math.random()<.12){document.body.classList.add('jolt');setTimeout(function(){document.body.classList.remove('jolt')},220);if(ac&&on)knock()}
},9500);
}
try{console.log('%cWhy are you looking inside?','color:#b3121f;font-size:18px;font-family:Georgia,serif')}catch(e){}
/* spatial whisper & erratic glitch on hovering portraits or redacted text */
document.querySelectorAll('.fig,.redact').forEach(function(el){el.addEventListener('pointerenter',function(){if(ac&&on&&Math.random()<.45)whisper();if(!reduce&&el.classList.contains('fig')&&Math.random()<.25){el.classList.add('glitch-hit');staticBurst();setTimeout(function(){el.classList.remove('glitch-hit')},95)}})});
document.querySelectorAll('a.btn[href*="github"],#watcher').forEach(function(el){el.addEventListener('pointerenter',function(){if(ac&&on)tone(52,74,ac.currentTime,.25,.05,.4,'sine')})});
/* persistent haunting via localStorage */
try{var v=parseInt(localStorage.getItem('vz-visits')||'136',10)+1;localStorage.setItem('vz-visits',v);var vel=$('visitors');if(vel)vel.textContent=String(v).padStart(7,'0');if(v>137){var stmp=$('stamp');if(stmp&&!scared)stmp.textContent='STILL HERE';var fRed=document.querySelector('footer .red');if(fRed)fRed.textContent='It remembered you.'}}catch(e){}
/* copy trap & interactive dark-space knocking */
document.addEventListener('copy',function(){sayStalker('Do not take this with you.');if(ac&&on)tap()});
var knockReplies=['Stop knocking.','Someone answered.','Do not touch the glass.','Right behind you.'];
document.addEventListener('click',function(e){if($('gate')&&!$('gate').classList.contains('gone'))return;if(e.target.closest('a,button,#stamp,.svg-eye,.redact'))return;if(!reduce){var kr=document.createElement('div');kr.className='knock-ring';kr.style.left=e.clientX+'px';kr.style.top=e.clientY+'px';document.body.appendChild(kr);setTimeout(function(){kr.remove()},760)}if(ac&&on)(Math.random()<.5?drip:tap)();if(Math.random()<.28)sayStalker(knockReplies[Math.floor(Math.random()*knockReplies.length)],2200)});
/* interactive stamp & stitched eye */
var stamps=['Observed','FOUND YOU','TOO CLOSE','STILL HERE'],si=0,stmpEl=$('stamp'),svgEye=document.querySelector('.svg-eye');
if(stmpEl)stmpEl.addEventListener('click',function(){si=(si+1)%stamps.length;stmpEl.textContent=stamps[si];if(ac&&on)tap()});
if(svgEye)svgEye.addEventListener('click',function(){svgEye.classList.add('shut');setTimeout(function(){svgEye.classList.remove('shut')},220);if(!reduce){document.body.classList.add('jolt');setTimeout(function(){document.body.classList.remove('jolt')},220)}if(ac&&on)tap()});
/* rapid scroll ("running") detection */
var lastY=scrollY,lastST=Date.now(),runCd=0;
addEventListener('scroll',function(){var now=Date.now(),dy=Math.abs(scrollY-lastY);if(dy>700&&now-lastST<260&&now-runCd>8000){runCd=now;flashTear();sayStalker('Running will not help.',2400)}if(now-lastST>260){lastY=scrollY;lastST=now}},{passive:true});
/* fake screenshot capture on Alt+S or typing "vincenzo" */
var kbuf='';
function triggerSnap(){if(!reduce){var sf=$('snapFlash');if(sf){sf.classList.add('on');setTimeout(function(){sf.classList.remove('on')},110)}}if(ac&&on)tap();var sub=$('subliminal');if(sub){sub.textContent='CAPTURED.';sub.classList.add('show');setTimeout(function(){sub.classList.remove('show')},1400)}}
document.addEventListener('keydown',function(e){if(e.altKey&&e.key.toLowerCase()==='s'){e.preventDefault();triggerSnap();return}if(e.key.length===1){kbuf=(kbuf+e.key.toLowerCase()).slice(-8);if(kbuf==='vincenzo'){kbuf='';triggerSnap()}}});
/* countdown that only pretends to matter */
var DAY=72*3600e3,start=Date.now(),tickT=0;try{start=+localStorage.getItem('vz-start')||start;localStorage.setItem('vz-start',start)}catch(e){}
function tick(){var left=start+DAY-Date.now(),s=$('switch');if(left<=0){s.textContent='00:00:00';$('switchNote').textContent='The keeper did not return. Nothing was deleted. Probably.';clearInterval(tickT);return}if(!reduce&&Math.random()<.03){s.textContent=Math.random()<.5?'00:00:00':'IT IS HERE';return}var q=Math.floor(left/1000);s.textContent=pad(Math.floor(q/3600))+':'+pad(Math.floor(q/60)%60)+':'+pad(q%60)}
tick();tickT=setInterval(tick,1000);
/* White Day style patrolling presence: keyring clinks approach; turn off the tube light */
var patT=0;
function schedulePatrol(){clearTimeout(patT);patT=setTimeout(function(){
if(!document.hidden&&!reduce&&$('gate')&&$('gate').classList.contains('gone')){
var cs=$('corridorShadow');if(cs)cs.classList.add('near');
if(ac&&on){keys(.04);steps()}
sayStalker(lit?'Turn off the light. Don\'t move.':'Hold still. Something is in the hall.',3600);
setTimeout(function(){if(ac&&on)keys(.09)},1600);
setTimeout(function(){
if(lit){if(ac&&on)stinger();flashTear();crackFlash();var sub=$('subliminal');if(sub){sub.textContent='IT SAW THE LIGHT.';sub.classList.add('show');setTimeout(function(){sub.classList.remove('show')},1200)}lit=false;$('lamp').setAttribute('aria-pressed',false);hum(false);dk(1)}
else{sayStalker('It walked past.',1800);if(ac&&on)breath()}
if(cs)cs.classList.remove('near');
},4200)}
schedulePatrol()},32000+Math.random()*22000)}
schedulePatrol();
/* interactive left-edge peeking entity: flinches if you shine your pointer near it */
var peeking=false,peekT=0,peekEl=$('peekEntity');
function endPeek(caught){if(!peeking||!peekEl)return;peeking=false;peekEl.classList.remove('show');if(caught){peekEl.classList.add('flinch');if(ac&&on)scrape();flashTear();crackFlash();sayStalker('I saw you.',2000);setTimeout(function(){peekEl.classList.remove('flinch')},300)}}
function schedulePeek(){clearTimeout(peekT);peekT=setTimeout(function(){
if(!document.hidden&&!reduce&&peekEl&&$('gate')&&$('gate').classList.contains('gone')){peeking=true;peekEl.classList.add('show');setTimeout(function(){endPeek(false)},5500)}
schedulePeek()},22000+Math.random()*16000)}
schedulePeek();
addEventListener('pointermove',function(e){if(peeking&&e.clientX<innerWidth*.25)endPeek(true)},{passive:true});
/* the tab title & icon notice when you leave */
var title=document.title,msgs=['Come back.','I can still see you.','Do not leave.'],mi=0,ico=document.querySelector('link[rel="icon"]'),ico0=ico?ico.href:'';
var icoRed="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64'%3E%3Crect width='64' height='64' fill='%23b3121f'/%3E%3Ccircle cx='32' cy='32' r='14' fill='%23050605'/%3E%3Ccircle cx='32' cy='32' r='4' fill='%23fff'/%3E%3C/svg%3E";
document.addEventListener('visibilitychange',function(){if(document.hidden){document.title=msgs[mi++%msgs.length];if(ico)ico.href=icoRed}else{document.title='You came back.';if(ico&&ico0)ico.href=ico0;setTimeout(function(){document.title=title},1800)}})
})();
