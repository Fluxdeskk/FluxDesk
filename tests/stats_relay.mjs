// The usage statistics relay with a stand-in for Aptabase. With --live and
// APTABASE_KEY set, it passes one report marked as a test to the real service.
import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import relay,{parse} from "../packaging/stats-relay/worker.mjs";
const live=process.argv.includes("--live");
const key=live?process.env.APTABASE_KEY:"A-US-0123456789";
const good={events:["first_run","active_month","active_day"],version:"1.0.0",edition:"Lite",system:"macOS",systemVersion:"26.1",processor:"arm64"};
const env={APTABASE_KEY:key,LIMIT:{limit:async()=>({success:true})}};
function request(body,{method="POST",path="/report",headers={},country="NL"}={}) {
  const text=typeof body==="string"?body:JSON.stringify(body);
  const made=new Request("https://relay.test"+path,{method,...(method==="POST"?{body:text}:{}),
    headers:{"Content-Type":"application/json","Content-Length":String(Buffer.byteLength(text)),"CF-Connecting-IP":"203.0.113.7",...headers}});
  Object.defineProperty(made,"cf",{value:{country}});
  return made;
}
if (live) {
  const {status}=await relay.fetch(request({...good,debug:true}),env);
  console.log(status===204?"Aptabase accepted a test report through the relay.":`Not accepted: ${status}`);
  process.exit(status===204?0:1);
}
const sent=[];
let reply=()=>new Response("{}");
globalThis.fetch=async(url,options)=>{sent.push({url,...options});return reply();};
const send=async(...given)=>{
  const response=await relay.fetch(request(...given),env);
  // Whatever happens, no answer has contents, let alone the key.
  assert.equal(await response.text(),"");
  assert(!JSON.stringify([...response.headers]).includes(key));
  return response.status;
};
// A good report arrives complete, with the key, and without the person's address.
assert.equal(await send(good),204);
assert.equal(sent.length,1);
assert.equal(sent[0].url,"https://us.aptabase.com/api/v0/events");
assert.equal(sent[0].headers["App-Key"],key);
assert.equal(sent[0].redirect,"manual");
const passed=JSON.parse(sent[0].body);
assert.deepEqual(passed.map(e=>e.eventName),good.events);
for (const event of passed) {
  assert.deepEqual(Object.keys(event).sort(),["eventName","props","sessionId","systemProps","timestamp"]);
  assert.match(event.sessionId,/^\d{18}$/);
  assert(Math.abs(Number(event.sessionId.slice(0,10))-Date.now()/1000)<5);
  assert.deepEqual(event.systemProps,{isDebug:false,osName:"macOS",osVersion:"26.1",appVersion:"1.0.0",sdkVersion:"fluxdesk-relay@1"});
  assert.deepEqual(event.props,{processor:"arm64",edition:"Lite",country:"NL"});
}
assert(!JSON.stringify(sent[0]).includes("203.0.113.7"));
// The phone app is a system of its own.
assert.equal(parse(JSON.stringify({...good,system:"Android",systemVersion:"14"})).system,"Android");
// Anything else is refused and goes nowhere.
sent.length=0;
const {version,...short}=good;
for (const bad of ["","{","null","[]","1",{},short,{...good,extra:"x"},{...good,events:[]},{...good,events:"first_run"},{...good,events:["other"]},
                   {...good,events:["active_day","active_day"]},{...good,events:[["active_day"]]},{...good,version:"1.0.0\n"},{...good,version:1},{...good,edition:"Pro"},
                   {...good,system:"<b>"},{...good,systemVersion:"x".repeat(61)},{...good,systemVersion:"1\r\nApp-Key: x"},{...good,processor:""},{...good,debug:"yes"},
                   '{"__proto__":{"version":"1.0.0"},"events":["active_day"]}']) {
  assert.equal(parse(typeof bad==="string"?bad:JSON.stringify(bad)),null,JSON.stringify(bad));
  assert.equal(await send(bad),400,JSON.stringify(bad));
}
assert.equal(await send(good,{path:"/"}),404);
assert.equal(await send(good,{method:"GET"}),405);
assert.equal(await send(good,{headers:{"Content-Type":"text/plain"}}),415);
assert.equal(await send(good,{headers:{"Content-Length":"99999"}}),413);
assert.equal(await send(" ".repeat(2000)+JSON.stringify(good),{headers:{"Content-Length":"10"}}),400);
env.LIMIT.limit=async({key})=>{assert.equal(key,"203.0.113.7");return {success:false};};
assert.equal(await send(good),429);
env.LIMIT.limit=async()=>({success:true});
for (const wrong of [undefined,"","A-SH-1","A-US-1/../x"]) {
  env.APTABASE_KEY=wrong;assert.equal(await send(good),503);
}
env.APTABASE_KEY=key;
assert.equal(sent.length,0);
// Aptabase's answers stay here, as they can repeat the key.
for (const answer of [()=>Response.json({error:`Application not found with given app key: ${key}.`}),()=>new Response("no",{status:500}),
                      ()=>new Response(null,{status:307,headers:{Location:"https://elsewhere.test/"}}),()=>new Response("<html>"),()=>{throw new Error(key);}]) {
  reply=answer;assert.equal(await send(good),502);
}
reply=()=>new Response("{}");
await send(good,{country:"T1"});assert.equal(JSON.parse(sent.at(-1).body)[0].props.country,"");
env.APTABASE_KEY="A-EU-1";assert.equal(await send({...good,events:["active_day"],debug:true}),204);
assert(sent.at(-1).url.startsWith("https://eu.aptabase.com/") && JSON.parse(sent.at(-1).body)[0].systemProps.isDebug===true);
// The key is a secret of the Worker, never part of its files.
for (const file of ["worker.mjs","wrangler.jsonc"])
  assert.doesNotMatch(readFileSync(new URL("../packaging/stats-relay/"+file,import.meta.url),"utf8"),/A-(US|EU|SH)-\d/);
console.log("Statistics relay passed.");
