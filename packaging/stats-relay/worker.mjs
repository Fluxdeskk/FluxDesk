// Takes anonymous usage reports from FluxDesk and passes them to Aptabase, on
// Cloudflare Workers. It holds the Aptabase key as the secret APTABASE_KEY, so
// the key is in no app, build or source file. The app only knows this address.
//
// Anyone can find that address and send made-up reports. So it takes only the
// exact fields and values below, limits how many come from one address, and
// says nothing about the key or about what Aptabase answered. It keeps and
// logs nothing. See guides/distribution.md, "Usage and download numbers".
const hosts={US:"https://us.aptabase.com",EU:"https://eu.aptabase.com"};
const events=["first_run","active_month","active_day"];
const fields={
  version:/^\d{1,3}\.\d{1,3}\.\d{1,3}$/,
  edition:/^(Full|Lite)$/,
  system:/^(Windows|macOS|Linux|Android)$/,
  systemVersion:/^[A-Za-z0-9._ -]{1,60}$/,
  processor:/^[a-z0-9_]{1,20}$/
};
const largest=1024;
const answer=status=>new Response(null,{status,headers:{"Cache-Control":"no-store"}});

// The report, or null when anything in it is unexpected.
export function parse(text) {
  let report;
  try {report=JSON.parse(text);} catch {return null;}
  if (!report || typeof report!=="object" || Array.isArray(report)) return null;
  const {events:names,debug=false,...values}=report;
  if (!Array.isArray(names) || !names.length || names.length>events.length || new Set(names).size!==names.length ||
      !names.every(name=>events.includes(name)) || typeof debug!=="boolean") return null;
  if (Object.keys(values).length!==Object.keys(fields).length) return null;
  for (const [name,form] of Object.entries(fields))
    if (!Object.hasOwn(values,name) || typeof values[name]!=="string" || !form.test(values[name])) return null;
  return {...values,names,debug};
}

export default {
  async fetch(request,env) {
    if (new URL(request.url).pathname!=="/report") return answer(404);
    if (request.method!=="POST") return answer(405);
    const region=/^A-(US|EU)-\d+$/.exec(env.APTABASE_KEY??"")?.[1];
    if (!region || !env.LIMIT) return answer(503); // Not set up.
    const {success}=await env.LIMIT.limit({key:request.headers.get("CF-Connecting-IP")??"unknown"});
    if (!success) return answer(429);
    if (request.headers.get("Content-Type")!=="application/json") return answer(415);
    const length=request.headers.get("Content-Length");
    if (!/^\d{1,9}$/.test(length??"")) return answer(411);
    if (Number(length)>largest) return answer(413);
    const text=await request.text();
    const report=text.length<=largest?parse(text):null;
    if (!report) return answer(400);

    const now=Date.now(),random=crypto.getRandomValues(new Uint32Array(2));
    // Aptabase reads a time from this: seconds, then eight digits with their leading zeros.
    const sessionId=Math.floor(now/1000)+String(random[0]%100000000).padStart(8,"0");
    const country=/^[A-Z]{2}$/.test(request.cf?.country??"")?request.cf.country:"";
    const body=JSON.stringify(report.names.map(eventName=>({
      timestamp:new Date(now).toISOString(),sessionId,eventName,
      systemProps:{isDebug:report.debug,osName:report.system,osVersion:report.systemVersion,
                   appVersion:report.version,sdkVersion:"fluxdesk-relay@1"},
      props:{processor:report.processor,edition:report.edition,country}
    })));
    try {
      const reply=await fetch(hosts[region]+"/api/v0/events",{
        method:"POST",body,redirect:"manual",signal:AbortSignal.timeout(10000),
        // Aptabase counts the day's users by address and this header. All reports come from
        // here, so a random part keeps them apart. The person's own address stays here.
        headers:{"Content-Type":"application/json","App-Key":env.APTABASE_KEY,
                 "User-Agent":`FluxDesk/${report.version} (${report.system}) ${random[1].toString(16)}`}
      });
      // An unknown key or a used-up plan also gets 200, with the reason under "error". That
      // reason can repeat the key, so it goes nowhere.
      const result=reply.status===200?await reply.json():{error:true};
      return answer(result && typeof result==="object" && !("error" in result)?204:502);
    } catch {
      return answer(502);
    }
  }
};
