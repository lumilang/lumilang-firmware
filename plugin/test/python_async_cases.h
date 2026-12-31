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

/* A step past the bound ends its task alone; one that goes on all the same ends the app. */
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
 * other, two overruns at once, a step that spends its time in one C call. */
static void async_overruns(void)
{
    ok(async_app("lumilang.on('go', lambda: L(sum(map(lambda x: 1, range(1000000000)))))\nL('up')\n") && logged("up", 2000) && cap_python_verb("go"), "a handler whose loop is a built-in over a lambda");
    app_ends("a built-in over a lambda", "one handler ran past");
    ok(async_app("async def run(name, loop):\n    try:\n        loop()\n    finally:\n        L(name)\ndef spin():\n    while True:\n        pass\n"
                 "for name, loop in ((1, lambda: sum(map(lambda x: 1, range(1000000000)))), (2, spin), (3, spin)):\n    asyncio.create_task(run(name, loop))\nlumilang.on('tap', lambda: L('tap'))\n")
           && logged("1 2 3", 9000) && cap_python_verb("tap"), "the same in a task, and two endless ones after it (%s)", literal_of("log"));
    ok(logged("1 2 3 tap", 2000) && !cap_python_over(), "each ends alone, the app goes on (%s)", cap_python_over() ? cap_python_over() : "-");
    app_closed("overruns");
    ok(async_app("async def ends():\n    L(sum(range(90000000)) > 0)\nasync def sleeps():\n    sum(range(90000000))\n    await asyncio.sleep_ms(1)\n    L('slept')\n"
                 "async def waits(task):\n    await task\nlong = asyncio.create_task(ends())\nfor n in range(200):   # the loop wakes them, branch by branch, right after that step\n    asyncio.create_task(waits(long))\n"
                 "asyncio.create_task(sleeps())\nlumilang.on('tap', lambda: L('tap'))\n")
           && logged("True slept", 30000) && cap_python_verb("tap"), "a step that spends its time in one C call and then ends or waits (%s)", literal_of("log"));
    ok(logged("True slept tap", 2000) && !cap_python_over(), "is over, not the loop's fault (%s)", cap_python_over() ? cap_python_over() : "-");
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
           && logged("up", 2000) && cap_python_verb("a") && cap_python_verb("c"), "tasks that wait on each other are cancelled");
    ok(logged("up a True c True", 2000), "which says so (%s)", literal_of("log"));
    app_closed("a ring of tasks");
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

static void case_async(void)
{
    async_beside();
    async_busy();
    async_requests();
    async_bodies();
    async_each();
    async_errors();
    async_endless();
    async_overruns();
    async_shared();
    async_withdrawn();
    async_mixed();
    async_closed();
    const char *plain = "import lumilang\nasync def go():\n    pass\nlumilang.on('go', go)\nlumilang.set(plain=1)\n";
    cap_python_lend_network(NULL);
    ok(cap_python_start(plain, strlen(plain)) && cap_python_verb("go") == false && cap_python_over() && strstr(cap_python_over(), "async needs the network allowed"),
       "a document's script has no tasks and says so (%s)", cap_python_over() ? cap_python_over() : "-");
    for (size_t at = 0; at < 3; at++) {
        static const char *const NAMES[] = {"time", "calendar", "asyncio"};
        char source[80];
        snprintf(source, sizeof source, "import %s\n", NAMES[at]);
        ok(!cap_python_start(source, strlen(source)) && cap_python_over() && strstr(cap_python_over(), "ImportError"), "nor the module %s", NAMES[at]);
    }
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
        "L(time.gmtime()[0], time.time() < 100000)\n";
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
