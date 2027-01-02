/* async handlers, tasks, fetch() and the clock of a network-granted app, for test_cap_python_dev.c. The server's /after/<ms>/<text>
 * answers late and counts the requests it holds at once; /cut/ ends and /stall/ stops in the middle of a body. @req PLG-191 @req PLG-192 */
#pragma once

/* `body` as an app, `U` the server's address. `L` keeps a list in the screen's key `log`. */
static bool async_app(const char *body)
{
    static char source[6000];
    snprintf(source, sizeof source,
             "import asyncio\nU = 'http://127.0.0.1:%d'\nwords = []\ndef L(*said):\n    words.extend(str(word) for word in said)\n"
             "    lumilang.set(log=' '.join(words))\nfetch = lumilang.http.fetch\n%s", s_port, body);
    fake_set("log", "\"\"");
    return app_starts(source);
}

static bool logged(const char *want, uint32_t ms)
{
    char literal[400];
    snprintf(literal, sizeof literal, "\"%s\"", want);
    return frames_until("log", literal, ms);
}

static void app_closed(const char *what)
{
    cap_python_stop();
    ok(app_gone(5000), "%s: the app ends with its document", what);
}

/* The app's own end, for `why`. */
static void app_ends(const char *what, const char *why)
{
    bool gone = app_gone(6000);
    for (uint32_t began = python_dev_now_ms(); !cap_python_over() && python_dev_now_ms() - began < 1000; python_dev_sleep_ms(1)) cap_python_tick(python_dev_now_ms());
    ok(gone && cap_python_over() && strstr(cap_python_over(), why), "%s: the app is over by '%s' (%s)", what, why, cap_python_over() ? cap_python_over() : "-");
}

/* While one handler waits for a request, a tap's handler and a timer run. */
static void async_beside(void)
{
    ok(async_app("async def go():\n    L('ask')\n    r = await fetch('GET', U + '/after/400/yes')\n    L(r.status, await r.text(), 'end')\n"
                 "def tick():\n    if words == ['up', 'ask', 'tap']:\n        L('tick')\n"
                 "lumilang.on('go', go)\nlumilang.on('tap', lambda: L('tap'))\nlumilang.every(100, tick)\nL('up')\n"), "an app with an async handler starts");
    ok(logged("up", 2000) && cap_python_verb("go") && logged("up ask", 1000), "its handler asks");
    ok(cap_python_verb("tap") && logged("up ask tap tick 200 yes end", 3000), "a tap and a timer run while it waits, then it goes on to its end (%s)", literal_of("log"));
    app_closed("beside");
}

static void async_busy(void)
{
    ok(async_app("now = [0, 0, 0]\nasync def slow():\n    now[0] += 1\n    now[1] += 1\n    now[2] = max(now[2], now[1])\n    await asyncio.sleep_ms(350)\n    now[1] -= 1\n"
                 "    if now[0] == 3:\n        L('most', now[2])\n"
                 "async def press():\n    L('press')\n    await asyncio.sleep(0.3)\n    L('done')\n"
                 "lumilang.every(100, slow)\nlumilang.on('p', lambda: press())\n"), "an app with a slow async timer starts");
    ok(logged("most 1", 4000), "a timer due in its own run is not started a second time (%s)", literal_of("log"));
    for (int press = 0; press < 3; press++) cap_python_verb("p");
    ok(logged("most 1 press done", 3000), "nor a button, by a lambda that returns the coroutine (%s)", literal_of("log"));
    ok(cap_python_verb("p") && logged("most 1 press done press done", 3000), "and once it ended a press counts again");
    app_closed("busy");
}

static void async_requests(void)
{
    ok(async_app("async def one(word):\n    r = await fetch('GET', U + '/after/120/' + word)\n    text = await r.text()\n    L(text, r.status, r.length, r.content_type, r.header('content-LENGTH'))\n"
                 "asyncio.create_task(one('a'))\nasyncio.create_task(one('bb'))\n"), "two tasks ask at once");
    ok(logged("a 200 1 text/plain 1 bb 200 2 text/plain 2", 4000), "both answers come back whole, in order, their headers kept past the end (%s)", literal_of("log"));
    ok(app_gone(3000) && !cap_python_over(), "an app whose tasks are done is over by itself");

    ok(async_app("async def text(path):\n    r = await fetch('GET', U + path)\n    return await r.text()\n"
                 "async def main():\n    L(*await asyncio.gather(*[text('/after/20/%d' % n) for n in range(7)]))\n"
                 "    for r in await asyncio.gather(fetch('GET', U + '/after/20/x'), fetch('GET', U + '/after/20/y')):\n        L(await r.text())\n"
                 "    try:\n        await asyncio.wait_for_ms(fetch('GET', U + '/after/600/late'), 100)\n    except asyncio.TimeoutError:\n        L('late')\n"
                 "    L(await text('/after/10/next'))\n"
                 "    r = await fetch('GET', U + '/api/config')\n    L((await r.json())['version'])\n"
                 "    r = await fetch('GET', U + '/none')\n    L(r.status)\n    r.close()\n    r.close()\n    L(r.status)\n"
                 "    r = await fetch('PUT', U + '/put', body='hello', auth=('basic', 'u', 'p'), headers={'X-Probe': 'dev-48'})\n    L((await r.text())[:3])\n"
                 "asyncio.create_task(main())\n"), "more requests than there are slots");
    ok(logged("0 1 2 3 4 5 6 x y late next 1 404 404 5 2", 9000), "queue, are gathered, are given up in time, parsed and closed (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
}

static void async_bodies(void)
{
    ok(async_app("async def main():\n    r = await fetch('GET', U + '/big.json')\n    s = lumilang.json.stream('.count')\n    size = 0\n"
                 "    async for chunk in r:\n        size += len(chunk)\n        for value in s.feed(chunk):\n            L(value)\n"
                 "    for value in s.end():\n        L(value)\n    L(size > 1000000)\n"
                 "    for path in ('/big.json', '/api/states', '/cut/', '/after/900/x', '/stall/'):\n"
                 "        try:\n            r = await fetch('GET', U + path)\n            await r.text()\n            L('whole')\n"
                 "        except (OSError, ValueError) as error:\n            L(type(error).__name__)\n"
                 "    held = []\n    for n in range(4):   # MicroPython takes no await in a comprehension\n        held.append(await fetch('GET', U + '/after/1/%d' % n))\n    big = await fetch('GET', U + '/big.json')\n"
                 "    r = await fetch('GET', U + '/after/1/through')\n    L(await r.text())\n"
                 "    try:\n        await big.text()\n    except OSError as error:\n        L('still' in str(error))\n"
                 "asyncio.create_task(main())\n"), "bodies of every kind");
    ok(logged("60000 True ValueError ValueError OSError OSError OSError through True", 20000),
       "a big one by the piece, too long, too long, broken, no answer, stalled; and forgotten ones make room (%s)", literal_of("log"));
    ok(app_gone(5000), "and the app is done");
}

static void async_errors(void)
{
    ok(async_app("async def main():\n    once = fetch('GET', U + '/after/1/x')\n    r = await once\n"
                 "    for again in (lambda: once, lambda: 5, lambda: None):\n        try:\n            await again()\n            L('no error')\n"
                 "        except (RuntimeError, TypeError) as error:\n            L(type(error).__name__)\n"
                 "    await r.text()\n    try:\n        await r.text()\n    except RuntimeError as error:\n        L('read already' in str(error))\n"
                 "    for url, bad in (('http://a b', {}), (U, {'auth': 3}), (U, {'headers': {'Host': 'x'}})):\n        try:\n            await fetch('GET', url, **bad)\n        except (ValueError, TypeError) as error:\n            L(type(error).__name__)\n"
                 "    try:\n        await fetch('GET', 'http://127.0.0.1:1/')\n    except OSError:\n        L('OSError')\n"
                 "    try:\n        asyncio.run(main())\n    except RuntimeError as error:\n        L('create_task' in str(error))\n"
                 "asyncio.create_task(main())\n"), "mistakes");
    ok(logged("RuntimeError TypeError TypeError True ValueError TypeError ValueError OSError True", 6000), "each says what it is (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");

    /* async_app() puts seven lines above the body. */
    ok(async_app("async def deep():\n    await asyncio.sleep_ms(5)\n    raise ValueError('lost?')\nasync def bad():\n    await deep()\n"
                 "lumilang.on('bad', lambda: bad())\nL('up')\n") && logged("up", 2000) && cap_python_verb("bad"), "a task raises");
    app_ends("a button's task", "on(\"bad\"), line 10: ValueError: lost?");
    ok(async_app("async def bad():\n    1 / 0\nlumilang.every(100, bad)\n"), "a timer's task raises");
    app_ends("a timer's task", "every(100), line 9: ZeroDivisionError: divide by zero");
    ok(async_app("async def bad():\n    await fetch('GET', 'http://127.0.0.1:1/')\nasyncio.create_task(bad())\nlumilang.every(1000, L)\n"), "a task of the app's own raises");
    app_ends("a task of its own", "task bad, line 9: OSError: http:");
    ok(async_app("async def wait():\n    await asyncio.sleep(9)\nasyncio.create_task(wait())\nlumilang.on('plain', lambda: 1 / 0)\nL('up')\n")
           && logged("up", 2000) && cap_python_verb("plain"), "a plain handler raises beside a task");
    app_ends("a plain handler", "ZeroDivisionError");
    ok(cap_python_over() && !strncmp(cap_python_over(), "ZeroDivisionError", 17), "in the words it had before");
}

/* A limit is an error that names it, and the app goes on. @req PLG-204 */
static void async_limits(void)
{
    ok(async_app("async def main():\n    r = await fetch('GET', U + '/big.json')\n    try:\n        await r.text()\n    except ValueError as error:\n        L('16384' in str(error), 'r.each(filter)' in str(error))\n"
                 "    try:\n        await asyncio.sleep(7 * 86400)\n    except OverflowError as error:\n        L('6 days' in str(error))\n"
                 "    held = []\n    try:\n        while True:\n            held.append(lumilang.json.stream('.a'))\n    except OSError as error:\n        L(len(held), 'close one' in str(error))\n"
                 "asyncio.create_task(main())\n"), "an app at its limits");
    ok(logged("True True True 4 True", 5000), "a body too long, a pause too long and too many documents each say so (%s)", literal_of("log"));
    ok(app_gone(3000) && !cap_python_over(), "and the app goes on to its end");
}

/* A step past the bound ends its task alone; one that goes on all the same ends the app. @req PLG-203 */
static void async_endless(void)
{
    ok(async_app("async def endless():\n    L('spin')\n    while True:\n        pass\nasync def fine():\n    await asyncio.sleep_ms(50)\n    for n in range(3):\n        await asyncio.sleep_ms(20)\n        L(n)\n"
                 "lumilang.on('spin', lambda: endless())\nlumilang.on('tap', lambda: L('tap'))\nlumilang.on('fine', fine)\nL('up')\n") && logged("up", 2000), "an app with an endless task");
    ok(cap_python_verb("fine") && cap_python_verb("spin") && logged("up spin 0 1 2", 5000), "which ends alone, the other goes on (%s)", literal_of("log"));
    ok(cap_python_verb("tap") && logged("up spin 0 1 2 tap", 2000) && !cap_python_over(), "and so do the taps");
    app_closed("endless");
    ok(async_app("async def stubborn():\n    while True:\n        try:\n            while True:\n                pass\n        except RuntimeError:\n            L('told')\n"
                 "asyncio.create_task(stubborn())\n") && logged("told", 4000), "one that swallows it is told once");
    app_ends("stubborn", "one handler ran past");
    ok(async_app("def spin():\n    while True:\n        pass\nasync def wait():\n    await asyncio.sleep(9)\nasyncio.create_task(wait())\nlumilang.on('spin', spin)\nL('up')\n")
           && logged("up", 2000) && cap_python_verb("spin"), "a plain endless handler beside a task");
    app_ends("a plain endless handler", "one handler ran past");
}

/* What once held the worker for good or took the whole app: a built-in that calls a lambda, a wait shared by two tasks, tasks that wait on each
 * other, two overruns at once, a step that never leaves one C call. */
static void async_overruns(void)
{
    ok(async_app("lumilang.on('go', lambda: L(sum(map(lambda x: 1, range(1000000000)))))\nL('up')\n") && logged("up", 2000) && cap_python_verb("go"), "a handler whose loop is a built-in over a lambda");
    app_ends("a built-in over a lambda", "one handler ran past");
    ok(async_app("async def run(name, loop):\n    try:\n        loop()\n    finally:\n        L(name)\ndef spin():\n    while True:\n        pass\n"
                 "for name, loop in ((1, lambda: sum(map(lambda x: 1, range(1000000000)))), (2, spin), (3, spin)):\n    asyncio.create_task(run(name, loop))\nlumilang.on('tap', lambda: L('tap'))\n")
           && logged("1 2 3", 9000) && cap_python_verb("tap"), "the same in a task, and two endless ones after it (%s)", literal_of("log"));
    ok(logged("1 2 3 tap", 2000) && !cap_python_over(), "each ends alone, the app goes on (%s)", cap_python_over() ? cap_python_over() : "-");
    app_closed("overruns");
    ok(async_app("async def ends():\n    L(sum(range(1000000000)) > 0)\nasync def sleeps():\n    sum(range(1000000000))\n    await asyncio.sleep_ms(1)\n    L('slept')\n"
                 "asyncio.create_task(ends())\nasyncio.create_task(sleeps())\nlumilang.on('tap', lambda: L('tap'))\nL('up')\n")
           && logged("up", 2000) && cap_python_verb("tap") && logged("up tap", 30000), "a step that spends its time in one C call is stopped in it, its task alone (%s)", literal_of("log"));
    ok(!cap_python_over(), "and the app goes on (%s)", cap_python_over() ? cap_python_over() : "-");
    app_closed("one C call");
}

/* What two tasks both want: one gets it, the other is told, and the loop goes on. */
static void async_shared(void)
{
    ok(async_app("one = fetch('GET', U + '/after/200/x')\nasync def share(name, what):\n    try:\n        got = await what\n        L(name, got if type(got) is str else got.status)\n        return got\n"
                 "    except RuntimeError as error:\n        L(name, 'once' in str(error))\nasync def main():\n    first = asyncio.create_task(share('a', one))\n    await asyncio.sleep_ms(1)\n    await share('b', one)\n"
                 "    text = (await first).text()\n    second = asyncio.create_task(share('c', text))\n    await asyncio.sleep_ms(1)\n    await share('d', text)\n    await second\n"
                 "    text = (await fetch('GET', U + '/stall/')).text()\n    for name in 'ef':\n        asyncio.create_task(share(name, text))\n    await asyncio.sleep_ms(100)\n    L('up')\n"
                 "asyncio.create_task(main())\n"), "two tasks await one fetch, then one text");
    ok(logged("b True a 200 d True c x f True up", 4000) || logged("b True a 200 c x d True f True up", 10), "the second is told, the first gets it (%s)", literal_of("log"));
    app_closed("shared waits");
    ok(async_app("async def read(name, r):\n    try:\n        L(name, await r.text())\n    except RuntimeError as error:\n        L(name, 'another' in str(error))\n"
                 "async def main():\n    r = await fetch('GET', U + '/after/1/x')\n    await asyncio.gather(read('a', r), read('b', r))\nasyncio.create_task(main())\n"), "two tasks read one answer");
    ok(logged("b True a x", 3000) || logged("a x b True", 10), "one of them does (%s)", literal_of("log"));
    app_closed("one answer");

    ok(async_app("box = {}\nasync def wait(name):\n    await box[name]\nfor name, other in ('ab', 'ba', 'ca'):\n    box[name] = asyncio.create_task(wait(other))\n"
                 "def stop(name):\n    try:\n        box[name].cancel()\n    except RuntimeError as error:\n        L(name, 'each other' in str(error))\n"
                 "lumilang.on('a', lambda: stop('a'))\nlumilang.on('c', lambda: stop('c'))\nlumilang.every(100, lambda: L('up') if not words else None)\n")
           && logged("up", 2000) && cap_python_verb("a"), "tasks that wait on each other are cancelled");
    app_ends("a ring of tasks", "one handler ran past");
}

/* What an app withdraws is not sent; what it gives up with a full heap does not end it; a pause is its own. */
static void async_withdrawn(void)
{
    ok(async_app("async def text(path):\n    return await (await fetch('GET', U + path)).text()\nasync def main():\n    before = int(await text('/orders'))\n"
                 "    asyncio.create_task(text('/after/200/first'))\n    order = text('/order')\n    asyncio.create_task(order)\n    await asyncio.sleep_ms(50)\n    order.close()\n"
                 "    L(int(await text('/orders')) - before)\nasyncio.create_task(main())\n"), "a coroutine closed while its request waits its turn");
    ok(logged("0", 4000), "the request is not sent (%s)", literal_of("log"));
    app_closed("withdrawn");
    ok(async_app("hog = []\nasync def main():\n    r = await fetch('GET', U + '/big.json')\n    for size in (1024, 16):\n        try:\n            while True:\n                hog.append(bytes(size))\n"
                 "        except MemoryError:\n            pass\n    await asyncio.sleep_ms(1500)\n    hog.clear()\n    L(r.status, 'lives')\nasyncio.create_task(main())\n"), "an answer given up with a full heap");
    ok(logged("200 lives", 8000), "ends nobody (%s, %s)", literal_of("log"), cap_python_over() ? cap_python_over() : "-");
    app_closed("a full heap");
    ok(async_app("async def main():\n    first = asyncio.sleep_ms(20)\n    asyncio.sleep_ms(3000)\n    await first\n    L('slept', hasattr(asyncio, 'run_until_complete'))\nasyncio.create_task(main())\n"),
       "two pauses made, one awaited");
    ok(logged("slept False", 1500), "each is its own, and the loop has no public name (%s)", literal_of("log"));
    app_closed("pauses");
    ok(async_app("async def reader(r):\n    L(len(await r.text()) > 50)\nasync def main():\n"
                 "    r = await fetch('GET', U + '/slow/AVTransport.GetTransportInfo.xml')\n    t = asyncio.create_task(reader(r))\n    await asyncio.sleep_ms(50)\n"
                 "    for late in (r.text, r.json):\n        u = asyncio.create_task(late())\n        u.cancel()\n        try:\n            await u\n        except asyncio.CancelledError:\n            L('cancelled')\n"
                 "    await t\n    r = await fetch('GET', U + '/after/1/ab')\n    r.text().close()\n    L(await r.text())\nasyncio.create_task(main())\n"), "a text() cancelled before it began");
    ok(logged("cancelled cancelled True ab", 5000), "leaves the answer to the task that reads it, and to a later text() (%s)", literal_of("log"));
    app_closed("a text() that never began");
}

/* An answer of which only the status was read, and which nothing names any more, does not hold the next request for the call bound. */
static void async_dropped(void)
{
    ok(async_app("async def status(path):\n    return (await fetch('GET', U + path)).status\nasync def later():\n    L(await status('/after/1/x'))\n"
                 "async def main():\n    began = lumilang.uptime()\n    for turn in range(3):\n        L(await status('/big.json'))\n"
                 "    r = await fetch('GET', U + '/big.json')\n    r = None\n    L(await status('/after/1/x'), lumilang.uptime() - began < 2400)   # four times the call bound: 3200\n"
                 "    r = await fetch('GET', U + '/big.json')\n    asyncio.create_task(later())\n    await asyncio.sleep_ms(700)\n    L('held', len(await r.__anext__()) > 0)\n    r = None\n"
                 "asyncio.create_task(main())\n"), "answers dropped unread");
    uint32_t began = python_dev_now_ms();
    ok(logged("200 200 200 200 True held True 200", 14000), "are closed for the next request; one that is still named is not (%s, %u ms)", literal_of("log"), (unsigned) (python_dev_now_ms() - began));
    app_closed("dropped");
}

/* A handler's plain generator is a result like any other. */
static void async_generators(void)
{
    static const char SCRIPT[] = "import lumilang\ndef steps():\n    for n in range(3):\n        yield n\nn = [0]\ndef tick():\n    n[0] += 1\n"
                                 "    lumilang.set(log=str(n[0]))\n    return steps()\nlumilang.every(20, tick)\n";
    fake_set("log", "\"\"");
    ok(app_starts(SCRIPT) && logged("6", 3000), "a timer whose handler returns a generator goes on in an app that is not async (%s)", literal_of("log"));
    app_closed("a generator");
    ok(async_app("def steps():\n    yield 1\nlumilang.every(20, lambda: steps())\n"), "in one that is");
    app_ends("a generator among tasks", "TypeError: a task waits with await, not with yield");
    ok(async_app("def steps():\n    yield\nlumilang.every(20, steps)\n"), "and one with a bare yield");
    app_ends("a bare yield", ", line 9: TypeError: a task waits with await, not with yield");
    ok(async_app("def bare():\n    yield\nk = asyncio.Lock()\nasync def held():\n    async with k:\n        await bare()\n"
                 "async def caught():\n    try:\n        await bare()\n    except TypeError:\n        L('caught')\n    await asyncio.sleep_ms(5)\n    L('on', t.done())\n"
                 "def stubborn():\n    for n in range(2):\n        try:\n            yield n\n        except TypeError:\n            pass\n"
                 "async def main():\n    global t\n    for wrong in (held, stubborn):\n        try:\n            await asyncio.create_task(wrong())\n        except TypeError:\n            L('told')\n"
                 "    async with k:\n        L('lock')\n    t = asyncio.create_task(caught())\n    await t\n    L('end')\nasyncio.create_task(main())\n")
           && logged("told told lock caught on False end", 3000), "a yield raises where it stands: its lock is free, and who catches it goes on (%s)", literal_of("log"));
    app_closed("a yield that is caught");
    ok(async_app("def bare():\n    yield\nasync def twice():\n    try:\n        for n in range(2):\n            try:\n                await bare()\n            except TypeError:\n                pass\n"
                 "    finally:\n        await asyncio.sleep_ms(3)\nasync def beat():\n    for n in range(20):\n        await asyncio.sleep_ms(5)\n    L('beat')\n"
                 "async def main():\n    b = asyncio.create_task(beat())\n    try:\n        await asyncio.create_task(twice())\n    except TypeError:\n        L('told')\n    await b\n    L('end')\nasyncio.create_task(main())\n")
           && logged("told beat end", 3000), "one that yields so twice and waits in its finally ends alone (%s)", literal_of("log"));
    app_closed("a yield caught twice");
    /* every way to wait goes on, one made long before it is awaited and one that is cancelled through its waiter too */
    ok(async_app("async def part(n):\n    await asyncio.sleep_ms(n)\n    return n\nasync def main():\n    early = asyncio.sleep_ms(1)\n    await asyncio.sleep_ms(30)\n    await early\n"
                 "    e = asyncio.Event()\n    l = asyncio.Lock()\n    async def sets():\n        async with l:\n            await asyncio.sleep_ms(0)\n            e.set()\n"
                 "    t = asyncio.create_task(sets())\n    await asyncio.sleep_ms(0)\n    async with l:\n        await e.wait()\n    await t\n    L(await asyncio.gather(part(1), part(2)))\n"
                 "    try:\n        await asyncio.wait_for_ms(part(500), 20)\n    except asyncio.TimeoutError:\n        L('late')\n"
                 "    async def holds():\n        await part(300)\n    h = asyncio.create_task(holds())\n    async def outer():\n        await h\n    o = asyncio.create_task(outer())\n    await asyncio.sleep_ms(5)\n    o.cancel()\n"
                 "    try:\n        await o\n    except asyncio.CancelledError:\n        L('cancelled')\nasyncio.create_task(main())\n")
           && logged("[1, 2] late cancelled", 4000), "sleep, Event, Lock, gather, wait_for and a cancelled waiter are waits (%s)", literal_of("log"));
    app_closed("every wait");
}

/* An app closed while tasks sleep, wait for an event and wait for requests leaves no byte and no task, a hundred times. */
static void async_closed(void)
{
    unsigned bad = 0;
    char named[300] = "";
    cap_python_stop();
    ok(app_gone(3000) && held_back(0, s_held_at_up, named, sizeof named, 3000), "nothing is held before (%s)", named);
    for (int round = 0; round < 100; round++) {
        bool up = async_app("e = asyncio.Event()\nasync def sleeps():\n    await asyncio.sleep(60)\nasync def waits():\n    await e.wait()\n"
                            "async def asks(ms):\n    r = await fetch('GET', U + '/after/%d/x' % ms)\n    await r.text()\n"
                            "async def reads():\n    r = await fetch('GET', U + '/big.json')\n    async for one in r.each('.items[] | {id, name}'):\n        pass\n"
                            "for task in (sleeps(), waits(), asks(40), asks(41), reads()):\n    asyncio.create_task(task)\nL('up')\n") && logged("up", 3000);
        if (round % 3) python_dev_sleep_ms((uint32_t) (round % 30));   /* before, in and after the first request */
        cap_python_stop();
        bad += !up || !app_gone(5000) || !held_back(0, s_held_at_up, named, sizeof named, 5000);
    }
    ok(!bad, "a hundred closed apps leave nothing (%u did; %s)", bad, named);
    ok(!cap_python_over(), "and a closed app is not over by a fault");
}

/* The blocking request() ends an awaited one, as it ends any running transfer. */
static void async_mixed(void)
{
    ok(async_app("async def big():\n    try:\n        r = await fetch('GET', U + '/big.json')\n        async for chunk in r:\n            await asyncio.sleep_ms(1)\n"
                 "    except OSError as error:\n        L('cut short' in str(error))\nasync def block():\n    await asyncio.sleep_ms(60)\n"
                 "    r = lumilang.http.request('GET', U + '/after/1/b')\n    L(r.read())\n    r.close()\n"
                 "asyncio.create_task(big())\nasyncio.create_task(block())\n"), "a blocking request beside an awaited one");
    ok(logged("b'b' True", 5000), "is answered, and the awaited one says it was cut (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
}

/* each(filter) over an answer's body. @req PLG-193 */
static void async_each(void)
{
    ok(async_app("async def main():\n    r = await fetch('GET', U + '/pulls.json')\n"
                 "    async for pull in r.each('.items[] | {id, title, by: .user.login, labels: [.labels[].name]}'):\n"
                 "        L(pull['id'], pull['title'], pull['by'], '+'.join(pull['labels']), len(pull))\n"
                 "    r = await fetch('GET', U + '/pulls.json')\n    async for all in r.each('{total_count, titles: [.items[].title]}'):\n        L(all['total_count'], len(all['titles']))\n"
                 "    try:\n        await r.text()\n    except RuntimeError:\n        L('read')\n"
                 "    r = await fetch('GET', U + '/pulls.json')\n    async for one in r.each('.items[].id'):\n        break\n    L(one)\n    r.close()\n"
                 "    r = await fetch('GET', U + '/after/1/5')\n    async for one in r.each('.'):\n        L(one)\n"
                 "asyncio.create_task(main())\n"), "answers read by a filter");
    ok(logged("1 one a x+y 4 2 two None  4 2 2 read 1 5", 5000), "objects with the names asked for, a missing one None (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");

    ok(async_app("async def read(path, text):\n    seen = 0\n    try:\n        r = await fetch('GET', U + path)\n        async for one in r.each(text):\n            seen += 1\n"
                 "    except (ValueError, OSError) as error:\n        print('SAID', seen, error)\n        L(seen, type(error).__name__)\n    r.close()\n"
                 "async def main():\n    for path, text in (('/title.json', '.items[] | {id, title}'), ('/labels.json', '.items[] | {id, names: [.labels[].name]}'), ('/bent.json', '.items[].id'),\n"
                 "                       ('/pulls.json', '.data.items[]'), ('/pulls.json', '.items[0]'), ('/after/1/no', '.'), ('/cut/', '.'), ('/big.json', '.')):\n"
                 "        await read(path, text)\nasyncio.create_task(main())\n"), "answers a filter stops at");
    ok(logged("0 ValueError 0 ValueError 2 ValueError 0 ValueError 0 ValueError 0 ValueError 0 ValueError 0 ValueError", 20000),
       "a string or list over the bound, a broken document, a path to nothing: raised, after what came before (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");

    ok(async_app("beats = 0\ndef beat():\n    global beats\n    beats += 1\nlumilang.every(5, beat)\nasync def main():\n    count = last = 0\n    r = await fetch('GET', U + '/big.json')\n"
                 "    async for one in r.each('.items[] | {id, name}'):\n        count += 1\n        last = one\n    L(count, last['id'], last['name'], beats > 20)\nasyncio.create_task(main())\n"),
       "a body fifteen times the app's heap");
    ok(logged("60000 59999 item 59999 True", 60000), "is read object by object, the timers going on (%s)", literal_of("log"));
    app_closed("each");
}

/* What a script hands asyncio's C half where no task runs, or that is no task: an error, never a write through it. */
static void case_async_guards(void)
{
    ok(async_app("async def f():\n    await asyncio.sleep(1)\ndef g():\n    yield from asyncio.sleep(1)\n"
                 "e = asyncio.Event()\nk = asyncio.create_task(f())\nq = asyncio.core._task_queue\nt = asyncio.Task(f(), 5)\nt.ph_key = asyncio.core.ticks()\nt.cancel()\n"   /* its own key, 0, is in the future for half of every 12.4 days */
                 "for wrong in (lambda: list(asyncio.sleep(1)), lambda: f().send(None), lambda: e.wait().send(None), lambda: list(g()), lambda: next(k),\n"
                 "              lambda: asyncio.gather(*k), lambda: q.push(5), lambda: q.push(k), lambda: q.remove(5), lambda: q.remove(asyncio.Task(f())),\n"
                 "              lambda: asyncio.task_failed(k, 5), lambda: k.coro.send(None)):\n"
                 "    try:\n        wrong()\n        L('none')\n    except (RuntimeError, ValueError, TypeError, AttributeError) as error:\n        L(type(error).__name__[0])\n"
                 "k.cancel()\n")
           && logged("A A A A A A A none A A R R", 2000), "asyncio used where no task runs raises (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
    ok(async_app("async def twice():\n    for _ in asyncio.sleep(0):\n        pass\n    await asyncio.sleep(0)\nasyncio.create_task(twice())\n"), "a task that forgot an await starts");
    app_ends("a forgotten await", "StopIteration");
    ok(async_app("def go():\n    asyncio.core._io_queue.wait_io_event(1)\nlumilang.on('go', go)\nasync def f():\n    await asyncio.sleep(60)\nasyncio.create_task(f())\nL('up')\n")
           && logged("up", 2000) && cap_python_verb("go"), "a handler that waits as the loop does");
    app_ends("a second loop", "the panel runs the loop");
    ok(async_app("async def f():\n    await asyncio.sleep(1)\nclass Own(asyncio.Task):\n    pass\nk = asyncio.create_task(f())\nk.data = Own(f())\nk.data.ph_key = asyncio.core.ticks()\nk.cancel()\nL('up')\n")
           && logged("up", 2000), "a task that waits on a task of the app's own class is cancelled");
    app_closed("a class of its own");
    static const char CALLED[] =   /* a finished task's callback runs in the loop itself, between two steps */
        "a = []\nb = []\nfor _ in range(40):\n    a = [a, a]\n    b = [b, b]\nasync def f():\n    await asyncio.sleep_ms(1)\n"
        "def tick():\n    pass\ndef over(*said):\n    L('called')\n    a == b\nlumilang.every(100, tick)\nk = asyncio.create_task(f())\nk.state = over\n";
    ok(async_app("a = []\nb = []\nfor _ in range(40):\n    a = [a, a]\n    b = [b, b]\nclass Q:\n    def peek(self):\n        return a == b\n"
                 "asyncio.core._task_queue = Q()\n"), "a queue of the app's own under asyncio's name starts");
    app_ends("a queue of its own", "one handler ran past");
    ok(async_app("class T:\n    def done(self):\n        L('asked')\n        return True\nasyncio.create_task = lambda coro: T()\nasync def tick():\n    pass\nlumilang.every(100, tick)\n"),
       "an app that gives something else for a task starts");
    app_ends("no task", "create_task() gives a task");
    ok(async_app(CALLED) && logged("called", 2000), "a task's callback that compares for ever");
    app_ends("a callback in the loop", "one handler ran past");
    static const char SHORT[] =   /* a little more room each time, until the import has enough */
        "hog = []\nshort = wrong = 0\ntry:\n    while True:\n        hog.append(b'x' * 200)\nexcept MemoryError:\n    pass\n"
        "while True:\n    try:\n        import asyncio\n        break\n    except MemoryError:\n        short += 1\n"
        "    hog.pop()\n    try:\n        import _asyncio\n        wrong += 1\n    except Exception:\n        pass\n"
        "hog.clear()\nasync def f():\n    await asyncio.sleep_ms(1)\n    lumilang.set(log='runs' if short > 3 and not wrong else 'no')\nasyncio.create_task(f())\n";
    fake_set("log", "\"\"");
    ok(app_starts(SHORT) && logged("runs", 5000), "an import that breaks off leaves nothing behind, and a later one works (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
    ok(async_app("import time\nfor name in ('_asyncio', '_panel'):\n    try:\n        __import__(name)\n    except ImportError:\n        L('no')\n"
                 "try:\n    time.gmtime(1000000000000000)\nexcept ValueError:\n    L('far')\n") && logged("no no far", 2000),
       "the halves under asyncio are not an app's, nor a year past 9999 (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
}

/* What the panel's C hands a task or takes from one while objects of the app stand in asyncio's place. */
static void case_async_handed(void)
{
    /* Two answers are whole at once. The app's queue drops the second while the loop is at the first, fills its memory and asks for it. */
    ok(async_app("c = asyncio.core\nq = c._task_queue\nio = c._io_queue\nstage = 0\nclass Q:\n    def push(self, t, *when):\n        global stage\n"
                 "        if stage == 1:\n            stage = 2\n        elif stage == 2 and len(io.map) == 2:\n            stage = 3\n            io.map.clear()\n            deep(0)\n"
                 "            try:\n                for n in range(40000):\n                    filler = [n] * 30\n            except MemoryError:\n                pass\n"
                 "            L('fetch' in str(type(next(io.poller)[0])))\n        q.push(t, *when)\n    def __getattr__(self, name):\n        return getattr(q, name)\n"
                 "def deep(n, *more):   # writes over the stack's old slots\n    a = b = c = d = e = f = g = h = n\n    return n if n > 6 else deep(n + 1)\n"
                 "def both(held):\n    for r in held:\n        r.text().send(None)\n"
                 "async def main():\n    global stage\n    held = []\n    for k in range(2):\n        held.append(await fetch('GET', U + '/after/1/x'))\n    await asyncio.sleep_ms(300)\n"
                 "    both(held)\n    held.clear()\n    deep(0, 0, 0, 0, 0)\n    stage = 1\n    await asyncio.sleep_ms(50)\nasyncio.create_task(main())\nc._task_queue = Q()\n")
           && logged("True", 8000), "a request dropped while the loop holds it is still that request (%s)", literal_of("log"));
    app_closed("a dropped request");

    /* The app's queue awaits the request again from inside the await that hands it over. */
    ok(async_app("w = fetch('GET', U + '/after/600/x')\nio = asyncio.core._io_queue\nclass Q:\n    asked = 0\n    def queue_read(self, s):\n        self.asked += 1\n"
                 "        if self.asked == 1:\n            w.send(None)\n        else:\n            io.queue_read(s)\n    def __getattr__(self, name):\n        return getattr(io, name)\n"
                 "async def f():\n    try:\n        await w\n    except RuntimeError as error:\n        L('once' in str(error))\nasync def g():\n    await asyncio.sleep_ms(200)\n    L('on')\n"
                 "asyncio.core._io_queue = Q()\nasyncio.create_task(f())\nasyncio.create_task(g())\n")
           && logged("True on", 3000), "a request that is awaited while it is being awaited is told so, the loop goes on (%s)", literal_of("log"));
    app_closed("a wait in a wait");

    /* It closes the wait instead: of a body, of a piece of it, and of a request that has not had its turn. */
    ok(async_app("io = asyncio.core._io_queue\nclass Q:\n    shut = False\n    def queue_read(self, s):\n        io.queue_read(s)\n        if self.shut:\n            s.close()\n"
                 "    def __getattr__(self, name):\n        return getattr(io, name)\nq = Q()\nasync def main():\n"
                 "    for take in (lambda r: r.text(), lambda r: r.json(), lambda r: r.__anext__(), lambda r: r.each('.a').__anext__(), lambda r: fetch('GET', U + '/after/1/x')):\n"
                 "        r = await fetch('GET', U + '/after/1/12')\n        w = take(r)\n        q.shut = True\n        try:\n            await w\n        except RuntimeError as error:\n            L('once' in str(error))\n"
                 "        q.shut = False\n        r.close()\n        await asyncio.sleep_ms(20)\n    L(await (await fetch('GET', U + '/after/1/on')).text())\nasyncio.core._io_queue = q\nasyncio.create_task(main())\n")
           && logged("True True True True True on", 6000), "a wait closed while it is handed over is told so, the loop goes on (%s)", literal_of("log"));
    app_closed("a wait closed in its await");

    ok(async_app("async def main():\n    for wrong in (5, 'ab', [1], (1, 2), 1.5, main):\n        for ask in (fetch, lumilang.http.request):\n            try:\n"
                 "                r = ask('GET', U, headers=wrong)\n                await r\n            except TypeError as error:\n                L('dict' in str(error))\nasyncio.create_task(main())\n")
           && logged("True True True True True True True True True True True True", 4000), "headers that are no dict are refused (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
}

static void case_async(void)
{
    async_beside();
    async_busy();
    async_requests();
    async_bodies();
    async_each();
    async_errors();
    async_limits();
    async_endless();
    async_overruns();
    async_shared();
    async_withdrawn();
    async_dropped();
    async_generators();
    async_mixed();
    async_closed();
    const char *plain = "import lumilang\nasync def go():\n    pass\nlumilang.on('go', go)\nlumilang.set(plain=1)\n";
    cap_python_lend_network(NULL);
    ok(cap_python_start(plain, strlen(plain)) && cap_python_verb("go") == false && cap_python_over() && strstr(cap_python_over(), "async needs the network allowed"),
       "a document's script has no tasks and says so (%s)", cap_python_over() ? cap_python_over() : "-");
    static const char *const NAMES[] = {"time", "calendar", "asyncio", "_asyncio", "_panel"};
    for (size_t at = 0; at < sizeof NAMES / sizeof *NAMES; at++) {
        char source[80], want[80];
        snprintf(source, sizeof source, "import %s\n", NAMES[at]);
        snprintf(want, sizeof want, *NAMES[at] == '_' ? "ImportError: no module named '%s'" : "ImportError: %s needs the network allowed", at == 2 ? "async" : NAMES[at]);
        ok(!cap_python_start(source, strlen(source)) && cap_python_over() && !strcmp(cap_python_over(), want), "nor the module %s (%s)", NAMES[at], cap_python_over() ? cap_python_over() : "-");
    }
    const char *generator = "import lumilang\ndef go():\n    yield 1\nlumilang.on('go', go)\nlumilang.set(plain=1)\n";
    ok(cap_python_start(generator, strlen(generator)) && cap_python_verb("go") && !cap_python_over(), "a document's handler that is a generator is none of this (%s)", cap_python_over() ? cap_python_over() : "-");
    cap_python_stop();
}

/* calling-capabilities.md's app of two buttons as it stands there, its address the loopback server's. */
static void case_async_example(void)
{
    char *begin = doc_example("# One button asks a web service");
    static const char ADDRESS[] = "\"https://api.github.com/zen\"";
    char *address = begin ? strstr(begin, ADDRESS) : NULL;
    ok(address != NULL, "the example names its address as %s", ADDRESS);
    if (!address) return;
    static char source[4096];
    snprintf(source, sizeof source, "%.*s'http://127.0.0.1:%d/after/500/yes'%s", (int) (address - begin), begin, s_port, address + strlen(ADDRESS));
    fake_set("sentence", "\"\"");
    fake_set("asking", "0");
    ok(app_starts(source) && frames_until("sentence", "\"Press Refresh\"", 2000), "the documented app starts");
    ok(cap_python_verb("refresh") && frames_until("sentence", "\"Asking ...\"", 300) && frames_until("asking", "1", 300), "a press asks");
    ok(cap_python_verb("cancel") && frames_until("sentence", "\"Cancelled\"", 300) && frames_until("asking", "0", 300), "Cancel works while it asks");
    ok(cap_python_verb("refresh") && frames_until("sentence", "\"yes\"", 4000), "and a new press gets its answer (%s)", literal_of("sentence"));
    app_closed("example");
}

static void case_clock(void)
{
    static const char ZONES[] =
        "import time, calendar\n"
        "L(time.gmtime()[0], time.time() < 5000000)\n";
    ok(async_app(ZONES) && logged("1970 True", 2000), "before the clock is known it is 1970 (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    fake_captime_answers(1798591188);   /* 2026-12-30 00:39:48 UTC */
    ok(async_app("import time, calendar\nL(time.time(), time.gmtime() == (2026, 12, 30, 0, 39, 48, 2, 364), time.localtime()[3])\n"
                 "L(calendar.timegm(time.gmtime()) == time.time(), calendar.timegm((2024, 2, 29, 12, 0, 0)), time.gmtime(1709208000)[:3])\n"
                 "L(time.gmtime(1709251200)[1:3], time.gmtime(1798761599)[:6], time.gmtime(1798761600))\n"
                 "L(time.localtime(1782864000)[3], time.localtime(1798758000)[:4], calendar.timegm((2100, 3, 1, 0, 0, 0)), calendar.timegm((1970, 1, 1, 0, 0, 0, 3, 1)))\n"
                 "for bad in ((2026, 13, 1, 0, 0, 0), (2026, 1)):\n    try:\n        calendar.timegm(bad)\n    except ValueError:\n        L('bad')\n"),
       "the clock is set");
    ok(logged("1798591188 True 1 True 1709208000 (2024, 2, 29) (3, 1) (2026, 12, 31, 23, 59, 59) (2027, 1, 1, 0, 0, 0, 4, 1) 2 (2027, 1, 1, 0) 4107542400 0 bad bad", 3000),
       "a date, a leap day, a year change and the zone's summer time (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
    fake_captime_reset();
    unsetenv("TZ");
    tzset();
    ok(async_app("import json\nL(1073741823 + 1, 1798591188 * 1000, json.dumps([1798591188000]), type(json.loads('1798591188')).__name__)\nlumilang.set(big=1798591188)\n")
           && logged("1073741824 1798591188000 [1798591188000] float", 2000) && frames_until("big", "1798591188", 1000), "whole numbers past 30 bits, JSON's still floats (%s)", literal_of("log"));
    ok(app_gone(3000), "and the app is done");
}
