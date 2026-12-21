/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "private.h"
#include <initguid.h>
#include "runtime_private.h"
#include <roapi.h>

static const WCHAR queueName[] = L"Windows.System.DispatcherQueue";
static const WCHAR controllerName[] = L"Windows.System.DispatcherQueueController";
static const GUID queueId = {0x603e88e4,0xa338,0x4ffe,{0xa4,0x57,0xa5,0xcf,0xb9,0xce,0xb8,0x99}};
static const GUID queue2Id = {0xc822c647,0x30ef,0x506e,{0xbd,0x1e,0xa6,0x47,0xae,0x66,0x75,0xff}};
static const GUID queueStaticsId = {0xa96d83d7,0x9371,0x4517,{0x92,0x45,0xd0,0x82,0x4a,0xc1,0x2c,0x74}};
static const GUID controllerId = {0x22f34e66,0x50db,0x4e36,{0xa9,0x8d,0x61,0xc0,0x1b,0x38,0x4d,0x20}};
static const GUID controllerStaticsId = {0x0a6c98e0,0x5198,0x49a2,{0xa3,0x13,0x3f,0x70,0xd1,0xf1,0x3c,0x27}};
static const GUID actionId = {0x5a648006,0x843a,0x4da9,{0x86,0x5b,0x9d,0x26,0xe5,0xdf,0xad,0x7b}};
static const GUID infoId = {0x36,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static DWORD queueSlot;
static HINSTANCE instance;

struct Handler : IUnknown
{
    STDMETHOD(Invoke)() PURE;
};

struct Completion : IUnknown
{
    STDMETHOD(Invoke)(IInspectable *, int) PURE;
};

struct Action : IInspectable
{
    STDMETHOD(put_Completed)(Completion *) PURE;
    STDMETHOD(get_Completed)(Completion **) PURE;
    STDMETHOD(GetResults)() PURE;
};

struct AsyncInfo : IInspectable
{
    STDMETHOD(get_Id)(UINT *) PURE;
    STDMETHOD(get_Status)(int *) PURE;
    STDMETHOD(get_ErrorCode)(HRESULT *) PURE;
    STDMETHOD(Cancel)() PURE;
    STDMETHOD(Close)() PURE;
};

class Shutdown final : public Action, public AsyncInfo
{
    CRITICAL_SECTION lock;
    Completion *handler = NULL;
    int status = 0;
    UINT id;

public:
    Shutdown()
    {
        static LONG next;
        id = InterlockedIncrement(&next);
        InitializeCriticalSection(&lock);
    }
    ~Shutdown()
    {
        if (handler)
            handler->Release();
        DeleteCriticalSection(&lock);
    }
    REFCOUNT(Shutdown)
    QUERY_BEGIN(Action)
        else if (iid == IID_IInspectable || iid == actionId)
            *out = static_cast<Action *>(this);
        else if (iid == infoId)
            *out = static_cast<AsyncInfo *>(this);
    QUERY_END
    INSPECTABLE(actionId, L"Windows.Foundation.IAsyncAction")

    void finish(int result)
    {
        EnterCriticalSection(&lock);
        Completion *callback = status ? NULL : handler;
        if (!status)
            status = result;
        if (callback)
            callback->AddRef();
        LeaveCriticalSection(&lock);
        if (callback)
        {
            callback->Invoke(static_cast<Action *>(this), result);
            callback->Release();
        }
    }

    STDMETHOD(put_Completed)(Completion *value) override
    {
        if (!value)
            return E_POINTER;
        EnterCriticalSection(&lock);
        if (handler)
        {
            LeaveCriticalSection(&lock);
            return E_ILLEGAL_METHOD_CALL;
        }
        replace(handler, value);
        int result = status;
        LeaveCriticalSection(&lock);
        return result ? value->Invoke(static_cast<Action *>(this), result) : S_OK;
    }
    STDMETHOD(get_Completed)(Completion **out) override
    {
        if (!out)
            return E_POINTER;
        EnterCriticalSection(&lock);
        if ((*out = handler))
            handler->AddRef();
        LeaveCriticalSection(&lock);
        return S_OK;
    }
    STDMETHOD(get_Id)(UINT *out) override
    {
        if (!out)
            return E_POINTER;
        *out = id;
        return S_OK;
    }
    STDMETHOD(get_Status)(int *out) override
    {
        if (!out)
            return E_POINTER;
        EnterCriticalSection(&lock);
        *out = status;
        LeaveCriticalSection(&lock);
        return S_OK;
    }
    STDMETHOD(GetResults)() override
    {
        int result;
        get_Status(&result);
        return !result ? E_ILLEGAL_METHOD_CALL : (result == 1 ? S_OK : E_ABORT);
    }
    STDMETHOD(get_ErrorCode)(HRESULT *out) override
    {
        if (!out)
            return E_POINTER;
        int result;
        get_Status(&result);
        *out = result == 2 ? E_ABORT : S_OK;
        return S_OK;
    }
    STDMETHOD(Cancel)() override { finish(2); return S_OK; }
    STDMETHOD(Close)() override
    {
        EnterCriticalSection(&lock);
        if (!status)
        {
            LeaveCriticalSection(&lock);
            return E_ILLEGAL_METHOD_CALL;
        }
        Completion *old = handler;
        handler = NULL;
        LeaveCriticalSection(&lock);
        if (old)
            old->Release();
        return S_OK;
    }
};

struct Queue : IInspectable
{
    STDMETHOD(CreateTimer)(IInspectable **) PURE;
    STDMETHOD(TryEnqueue)(Handler *, BYTE *) PURE;
    STDMETHOD(TryEnqueueWithPriority)(int, Handler *, BYTE *) PURE;
    STDMETHOD(add_ShutdownStarting)(IUnknown *, LONGLONG *) PURE;
    STDMETHOD(remove_ShutdownStarting)(LONGLONG) PURE;
    STDMETHOD(add_ShutdownCompleted)(IUnknown *, LONGLONG *) PURE;
    STDMETHOD(remove_ShutdownCompleted)(LONGLONG) PURE;
};

struct Queue2 : IInspectable
{
    STDMETHOD(get_HasThreadAccess)(BYTE *) PURE;
};

class Dispatcher final : public Queue, public Queue2
{
    struct Work
    {
        Handler *handler;
        int priority;
        Work *next;
    };
    Work *pending = NULL;
    CRITICAL_SECTION lock;
    HWND window = NULL;
    DWORD thread = GetCurrentThreadId();
    bool dedicated, closing = false;
    Shutdown *action = NULL;

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        if (msg == WM_NCCREATE)
        {
            Dispatcher *queue = (Dispatcher *)((CREATESTRUCTW *)lparam)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)queue);
            queue->AddRef();
        }
        Dispatcher *self = (Dispatcher *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (self && msg == WM_APP)
        {
            EnterCriticalSection(&self->lock);
            Work *work = self->pending;
            if (work)
                self->pending = work->next;
            bool done = !work && self->closing;
            LeaveCriticalSection(&self->lock);
            if (work)
            {
                work->handler->Invoke();
                work->handler->Release();
                delete work;
            }
            else if (done)
                DestroyWindow(hwnd);
            return 0;
        }
        if (self && msg == WM_NCDESTROY)
        {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            TlsSetValue(queueSlot, NULL);
            EnterCriticalSection(&self->lock);
            self->window = NULL;
            self->closing = true;
            Work *item = self->pending;
            self->pending = NULL;
            LeaveCriticalSection(&self->lock);
            while (item)
            {
                Work *next = item->next;
                item->handler->Release();
                delete item;
                item = next;
            }
            if (self->action)
                self->action->finish(1);
            if (self->dedicated)
                PostQuitMessage(0);
            self->Release();
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

public:
    explicit Dispatcher(bool dedicated) : dedicated(dedicated) { InitializeCriticalSection(&lock); }
    ~Dispatcher()
    {
        if (action)
            action->Release();
        DeleteCriticalSection(&lock);
    }
    REFCOUNT(Dispatcher)
    QUERY_BEGIN(Queue)
        else if (iid == queueId || iid == IID_IInspectable || iid == IID_IAgileObject)
            *out = static_cast<Queue *>(this);
        else if (iid == queue2Id)
            *out = static_cast<Queue2 *>(this);
    QUERY_END
    INSPECTABLE(queueId, queueName)

    HRESULT init()
    {
        WNDCLASSW wc = {};
        wc.hInstance = instance;
        wc.lpfnWndProc = windowProc;
        wc.lpszClassName = queueName;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return HRESULT_FROM_WIN32(GetLastError());
        window = CreateWindowExW(0, queueName, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, instance, this);
        if (!window)
            return HRESULT_FROM_WIN32(GetLastError());
        if (!TlsSetValue(queueSlot, this))
        {
            DestroyWindow(window);
            return E_OUTOFMEMORY;
        }
        return S_OK;
    }

    HRESULT shutdown(Action **out)
    {
        EnterCriticalSection(&lock);
        HRESULT hr = S_OK;
        if (closing)
            hr = E_ILLEGAL_METHOD_CALL;
        else if (out && !(action = new(std::nothrow) Shutdown))
            hr = E_OUTOFMEMORY;
        else if (!PostMessageW(window, WM_APP, 0, 0))
        {
            hr = HRESULT_FROM_WIN32(GetLastError());
            if (action)
                action->Release();
            action = NULL;
        }
        else
        {
            closing = true;
            if (out)
            {
                *out = action;
                action->AddRef();
            }
        }
        LeaveCriticalSection(&lock);
        return hr;
    }
    STDMETHOD(get_HasThreadAccess)(BYTE *out) override
    {
        if (!out)
            return E_POINTER;
        *out = thread == GetCurrentThreadId();
        return S_OK;
    }
    STDMETHOD(TryEnqueue)(Handler *handler, BYTE *out) override
    {
        return TryEnqueueWithPriority(0, handler, out);
    }
    STDMETHOD(TryEnqueueWithPriority)(int priority, Handler *handler, BYTE *out) override
    {
        if (!handler || !out)
            return E_POINTER;
        *out = FALSE;
        if (priority != -10 && priority != 0 && priority != 10)
            return E_INVALIDARG;
        Work *item = new(std::nothrow) Work{handler, priority, NULL};
        if (!item)
            return E_OUTOFMEMORY;
        handler->AddRef();
        EnterCriticalSection(&lock);
        if (!closing && PostMessageW(window, WM_APP, 0, 0))
        {
            Work **slot = &pending;
            while (*slot && (*slot)->priority >= priority)
                slot = &(*slot)->next;
            item->next = *slot;
            *slot = item;
            *out = TRUE;
        }
        LeaveCriticalSection(&lock);
        if (!*out)
        {
            handler->Release();
            delete item;
        }
        return S_OK;
    }
    STDMETHOD(CreateTimer)(IInspectable **) override { return E_NOTIMPL; }
    STDMETHOD(add_ShutdownStarting)(IUnknown *, LONGLONG *) override { return E_NOTIMPL; }
    STDMETHOD(remove_ShutdownStarting)(LONGLONG) override { return E_NOTIMPL; }
    STDMETHOD(add_ShutdownCompleted)(IUnknown *, LONGLONG *) override { return E_NOTIMPL; }
    STDMETHOD(remove_ShutdownCompleted)(LONGLONG) override { return E_NOTIMPL; }
};

class Controller final : public IInspectable
{
    Dispatcher *queue;
public:
    explicit Controller(Dispatcher *queue) : queue(queue) {}
    ~Controller()
    {
        queue->shutdown(NULL);
        queue->Release();
    }
    REFCOUNT(Controller)
    QUERY_BEGIN(IInspectable)
        QUERY(IInspectable)
        else if (iid == controllerId || iid == IID_IAgileObject)
            *out = this;
    QUERY_END
    INSPECTABLE(controllerId, controllerName)

    STDMETHOD(get_DispatcherQueue)(Queue **out)
    {
        if (!out)
            return E_POINTER;
        queue->AddRef();
        *out = queue;
        return S_OK;
    }
    STDMETHOD(ShutdownQueueAsync)(Action **out)
    {
        if (!out)
            return E_POINTER;
        *out = NULL;
        return queue->shutdown(out);
    }
};

static HRESULT createController(bool dedicated, IInspectable **out)
{
    *out = NULL;
    if (TlsGetValue(queueSlot))
        return E_ILLEGAL_METHOD_CALL;
    Dispatcher *queue = new(std::nothrow) Dispatcher(dedicated);
    if (!queue)
        return E_OUTOFMEMORY;
    Controller *controller = new(std::nothrow) Controller(queue);
    if (!controller)
    {
        queue->Release();
        return E_OUTOFMEMORY;
    }
    HRESULT hr = queue->init();
    if (FAILED(hr))
        controller->Release();
    else
        *out = controller;
    return hr;
}

struct Options
{
    DWORD size;
    int type, apartment;
};

struct Startup
{
    HANDLE ready;
    int apartment;
    IInspectable **result;
    HRESULT hr;
};

static DWORD WINAPI dispatchThread(void *param)
{
    Startup *start = (Startup *)param;
    int apartment = start->apartment;
    HRESULT hr = apartment ? RoInitialize(apartment == 2 ? RO_INIT_SINGLETHREADED : RO_INIT_MULTITHREADED) : S_OK;
    bool initialized = apartment && SUCCEEDED(hr);
    if (SUCCEEDED(hr))
        hr = createController(true, start->result);
    start->hr = hr;
    SetEvent(start->ready);
    if (SUCCEEDED(hr))
    {
        MSG msg;
        while (GetMessageW(&msg, NULL, 0, 0) > 0)
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (initialized)
        RoUninitialize();
    return 0;
}

STDAPI CreateDispatcherQueueController(Options options, IInspectable **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (options.size != sizeof(options) || options.apartment < 0 || options.apartment > 2)
        return E_INVALIDARG;
    if (options.type == 2)
        return createController(false, out);
    if (options.type != 1)
        return E_INVALIDARG;
    Startup start = {CreateEventW(NULL, FALSE, FALSE, NULL), options.apartment, out, E_FAIL};
    if (!start.ready)
        return HRESULT_FROM_WIN32(GetLastError());
    HANDLE thread = CreateThread(NULL, 0, dispatchThread, &start, 0, NULL);
    if (!thread)
        start.hr = HRESULT_FROM_WIN32(GetLastError());
    else
    {
        WaitForSingleObject(start.ready, INFINITE);
        CloseHandle(thread);
    }
    CloseHandle(start.ready);
    return start.hr;
}

struct Statics : IInspectable
{
    STDMETHOD(Get)(IInspectable **) PURE;
};

class Factory final : public IActivationFactory, public Statics
{
    bool controller;
public:
    explicit Factory(bool controller) : controller(controller) {}
    REFCOUNT(Factory)
    QUERY_BEGIN(IActivationFactory)
        QUERY(IActivationFactory)
        else if (iid == IID_IInspectable || iid == IID_IAgileObject)
            *out = static_cast<IActivationFactory *>(this);
        else if (iid == (controller ? controllerStaticsId : queueStaticsId))
            *out = static_cast<Statics *>(this);
    QUERY_END
    STDMETHOD(GetIids)(ULONG *count, IID **ids) override
    {
        return getIids(controller ? controllerStaticsId : queueStaticsId, count, ids);
    }
    STDMETHOD(GetRuntimeClassName)(HSTRING *out) override
    {
        const WCHAR *name = controller ? controllerName : queueName;
        return WindowsCreateString(name, wcslen(name), out);
    }
    STDMETHOD(GetTrustLevel)(TrustLevel *out) override
    {
        if (!out)
            return E_POINTER;
        *out = BaseTrust;
        return S_OK;
    }
    STDMETHOD(ActivateInstance)(IInspectable **out) override
    {
        if (!out)
            return E_POINTER;
        *out = NULL;
        return controller ? createController(false, out) : Get(out);
    }
    STDMETHOD(Get)(IInspectable **out) override
    {
        if (!out)
            return E_POINTER;
        if (controller)
            return CreateDispatcherQueueController({sizeof(Options), 1, 2}, out);
        Dispatcher *queue = (Dispatcher *)TlsGetValue(queueSlot);
        if (queue)
            queue->AddRef();
        *out = static_cast<Queue *>(queue);
        return S_OK;
    }
};

STDAPI DllGetActivationFactory(HSTRING name, IActivationFactory **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    UINT length;
    const WCHAR *value = WindowsGetStringRawBuffer(name, &length);
    bool controller = length == ARRAYSIZE(controllerName) - 1 && !wcscmp(value, controllerName);
    if (!controller && (length != ARRAYSIZE(queueName) - 1 || wcscmp(value, queueName)))
        return CLASS_E_CLASSNOTAVAILABLE;
    *out = new(std::nothrow) Factory(controller);
    return *out ? S_OK : E_OUTOFMEMORY;
}

extern "C" BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        instance = module;
        queueSlot = TlsAlloc();
        if (queueSlot == TLS_OUT_OF_INDEXES)
            return FALSE;
    }
    else if (reason == DLL_PROCESS_DETACH)
        TlsFree(queueSlot);
    return TRUE;
}
