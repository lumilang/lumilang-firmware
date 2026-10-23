# Who holds and who waits on esp-mqtt's API lock and on stdout's lock, in a wedged QEMU guest (qemu_reply_deadlock.py).
set pagination off
target remote :1234
python
import gdb

def value(expression):
    try:
        return gdb.parse_and_eval(expression)
    except gdb.error as error:
        print(f"  ({expression}: {error})")
        return None

def task_name(tcb):
    if tcb is None or int(tcb) == 0:
        return "nobody"
    return value(f"((TCB_t *) {int(tcb)})->pcTaskName").string()

def waiting(queue):
    waiters = value(f"&((Queue_t *) {queue})->xTasksWaitingToReceive")
    item, names = waiters["xListEnd"]["pxNext"], []
    for _ in range(int(waiters["uxNumberOfItems"])):
        names.append(task_name(item["pvOwner"]))
        item = item["pxNext"]
    return names

def lock(label, handle):
    if handle is None or int(handle) == 0:
        print(f"{label}: no lock")
        return
    queue = int(handle)
    holder = value(f"((Queue_t *) {queue})->u.xSemaphore.xMutexHolder")
    print(f"{label} {queue:#x}: held by {task_name(holder)}, waited on by {waiting(queue)}")

print("stdout =", value("stdout"))
lock("esp-mqtt api_lock", value("'mqtt_link.c'::s_client->api_lock"))
lock("stdout's FILE lock", value("(unsigned) stdout->lock"))
end
detach
