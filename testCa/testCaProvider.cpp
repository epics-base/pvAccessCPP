/* testCaProvider.cpp */
/*
 * Copyright information and license terms for this software can be
 * found in the file LICENSE that is included with the distribution
 */
/* Author:  Marty Kraimer Date: 2018.05 */

#include <cstddef>
#include <cstdlib>
#include <string>
#include <cstring>
#include <cstdio>

#include <epicsThread.h>
#include <epicsUnitTest.h>
#include <testMain.h>
#include <epicsVersion.h>
#include <envDefs.h>
#include <osiFileName.h>

#if defined(EPICS_VERSION_INT) && EPICS_VERSION_INT >= VERSION_INT(3,16,2,0)
    #define HAS_DBUNITTEST 1
    // Prevent deprecation warnings
    #define USE_TYPED_RSET
    #include <dbAccess.h>
    #include <errlog.h>
    #include <dbUnitTest.h>

    extern "C" int testIoc_registerRecordDeviceDriver(struct dbBase *pbase);
#else
    #define HAS_DBUNITTEST 0
#endif

#if defined(vxWorks) || defined(__rtems__)
    #define HAS_SYSTEM 0
#else
    #define HAS_SYSTEM 1
#endif

#include <pv/thread.h>
#include <pv/pvAccess.h>
#include <pv/convert.h>
#include <pv/caProvider.h>
#include <pv/requester.h>
#include <pv/status.h>
#include <pv/event.h>
#include <pv/lock.h>
#include <pv/pvIntrospect.h>
#include <pv/pvData.h>

// DEBUG output is disabled when run under an automated test harness
int DEBUG = 0;

// These need to be longer than you might expect for CI runs
#define CONNECTION_TIMEOUT 10.0
#define OPERATION_TIMEOUT  10.0

using namespace epics::pvData;
using namespace epics::pvAccess;
using std::string;


ChannelProvider::shared_pointer testChannelProvider;

// -------------------- TestChannel --------------------

class TestChannel;
typedef std::tr1::shared_ptr<TestChannel> TestChannelPtr;

class TestChannel:
    public ChannelRequester,
    public std::tr1::enable_shared_from_this<TestChannel>
{
public:
    POINTER_DEFINITIONS(TestChannel);
    string getRequesterName() { return "testChannel"; }
    void message(string const & message, MessageType messageType) {}

    virtual void channelCreated(const Status& status,
        Channel::shared_pointer const & channel)
    {
        if (channel->isConnected())
            waitForConnect.signal();
    }

    virtual void channelStateChange(Channel::shared_pointer const & channel,
        Channel::ConnectionState connectionState)
    {
        if (connectionState == Channel::CONNECTED)
            waitForConnect.signal();
    }

    string getChannelName() { return channelName; }
    Channel::shared_pointer getChannel() { return channel;}

    static TestChannelPtr create(string const & channelName)
    {
        TestChannelPtr testChannel(new TestChannel(channelName));
        testChannel->connect();
        return testChannel;
    }

    void connect()
    {
        if (!testChannelProvider)
            testAbort("No channel provider");
        channel = testChannelProvider->createChannel(channelName,
            shared_from_this(), ChannelProvider::PRIORITY_DEFAULT);
        if (!channel)
            throw std::runtime_error(channelName + " channelCreate failed ");
        waitConnect(CONNECTION_TIMEOUT);
    }

    void waitConnect(double timeout)
    {
        if (waitForConnect.wait(timeout)) return;
        throw std::runtime_error(channelName +
            " TestChannel::waitConnect failed ");
    }
private:
    TestChannel(string const & channelName) :
        channelName(channelName) {}
    string channelName;
    Event waitForConnect;
    Channel::shared_pointer channel;
};

class TestChannelGet;
typedef std::tr1::shared_ptr<TestChannelGet> TestChannelGetPtr;

class TestChannelGetRequester;
typedef std::tr1::shared_ptr<TestChannelGetRequester> TestChannelGetRequesterPtr;
typedef std::tr1::weak_ptr<TestChannelGetRequester> TestChannelGetRequesterWPtr;

class TestChannelGetRequester
{
public:
    virtual void getDone(
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet) = 0;
};

class TestChannelGet:
    public ChannelGetRequester,
    public std::tr1::enable_shared_from_this<TestChannelGet>
{
public:
    POINTER_DEFINITIONS(TestChannelGet);
    virtual string getRequesterName();
    virtual void message(string const & message, epics::pvData::MessageType messageType) {}
    virtual void channelGetConnect(
        const Status& status,
        ChannelGet::shared_pointer const & channelGet,
        Structure::const_shared_pointer const & structure);
    virtual void getDone(
        const Status& status,
        ChannelGet::shared_pointer const & channelGet,
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet);
    static TestChannelGetPtr create(
        TestChannelGetRequesterPtr const &getRequester,
        TestChannelPtr const &testChannel,
        PVStructurePtr const &  pvRequest);
    void connect();
    void waitConnect(double timeout);
    void get();
private:
    TestChannelGet(
        TestChannelGetRequesterPtr const &getRequester,
        TestChannelPtr const &testChannel,
        PVStructurePtr const &  pvRequest);

    TestChannelGetRequesterWPtr getRequester;
    TestChannelPtr testChannel;
    PVStructurePtr pvRequest;
    PVStructurePtr pvStructure;
    Event waitForConnect;
    ChannelGet::shared_pointer channelGet;
};

TestChannelGetPtr TestChannelGet::create(
    TestChannelGetRequesterPtr const &getRequester,
    TestChannelPtr const &testChannel,
    PVStructurePtr const &  pvRequest)
{
    TestChannelGetPtr testChannelGet(new TestChannelGet(getRequester,testChannel,pvRequest));
    testChannelGet->connect();
    testChannelGet->waitConnect(CONNECTION_TIMEOUT);
    return testChannelGet;
}

TestChannelGet::TestChannelGet(
    TestChannelGetRequesterPtr const &getRequester,
    TestChannelPtr const &testChannel,
    PVStructurePtr const &  pvRequest)
    : getRequester(getRequester),
      testChannel(testChannel),
      pvRequest(pvRequest)
{
}

string TestChannelGet::getRequesterName() {return "TestChannelGet";}

void TestChannelGet::channelGetConnect(
    const Status& status,
    ChannelGet::shared_pointer const & channelGet,
    Structure::const_shared_pointer const & structure)
{
    waitForConnect.signal();
}

void TestChannelGet::getDone(
    const Status& status,
    ChannelGet::shared_pointer const & channelGet,
    PVStructure::shared_pointer const & pvStructure,
    BitSet::shared_pointer const & bitSet)
{
    TestChannelGetRequesterPtr req(getRequester.lock());
    if(!req) return;
    if(status.isOK()) {
        req->getDone(pvStructure,bitSet);
        return;
    }
    string message = string("channel ")
      + testChannel->getChannelName()
      + " TestChannelGet::getDone  "
      + status.getMessage();
    throw std::runtime_error(message);
}

void TestChannelGet::connect()
{
    channelGet = testChannel->getChannel()->createChannelGet(shared_from_this(),pvRequest);
    if(!channelGet) throw std::runtime_error(testChannel->getChannelName() + " channelCreate failed ");
}

void TestChannelGet::waitConnect(double timeout)
{
    if(waitForConnect.wait(timeout)) return;
    throw std::runtime_error(testChannel->getChannelName() + " TestChannelGet::waitConnect failed ");
}


void TestChannelGet::get()
{
    channelGet->get();
}

class TestChannelPut;
typedef std::tr1::shared_ptr<TestChannelPut> TestChannelPutPtr;

class TestChannelPutRequester;
typedef std::tr1::shared_ptr<TestChannelPutRequester> TestChannelPutRequesterPtr;
typedef std::tr1::weak_ptr<TestChannelPutRequester> TestChannelPutRequesterWPtr;

class TestChannelPutRequester
{
public:
    virtual void putDone() = 0;
};

class TestChannelPut:
    public ChannelPutRequester,
    public std::tr1::enable_shared_from_this<TestChannelPut>
{
public:
    POINTER_DEFINITIONS(TestChannelPut);
    virtual string getRequesterName();
    virtual void message(string const & message, MessageType messageType) {}
    virtual void channelPutConnect(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut,
        Structure::const_shared_pointer const & structure);
    virtual void putDone(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut);
    virtual void getDone(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut,
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet);
    static TestChannelPutPtr create(
        TestChannelPutRequesterPtr const &putRequester,
        TestChannelPtr const &testChannel);
    void connect();
    void waitConnect(double timeout);
    void put(string const & value);
private:
    TestChannelPut(
        TestChannelPutRequesterPtr const &putRequester,
        TestChannelPtr const &testChannel);

    TestChannelPutRequesterWPtr putRequester;
    TestChannelPtr testChannel;
    PVStructurePtr pvStructure;
    BitSetPtr bitSet;
    Event waitForConnect;
    ChannelPut::shared_pointer channelPut;
};

TestChannelPutPtr TestChannelPut::create(
    TestChannelPutRequesterPtr const &putRequester,
    TestChannelPtr const &testChannel)
{
    TestChannelPutPtr testChannelPut(new TestChannelPut(putRequester,testChannel));
    testChannelPut->connect();
    testChannelPut->waitConnect(CONNECTION_TIMEOUT);
    return testChannelPut;
}

TestChannelPut::TestChannelPut(
    TestChannelPutRequesterPtr const &putRequester,
    TestChannelPtr const &testChannel)
    : putRequester(putRequester),
      testChannel(testChannel)
{
}

string TestChannelPut::getRequesterName() {return "TestChannelPut";}

void TestChannelPut::channelPutConnect(
    const Status& status,
    ChannelPut::shared_pointer const & channelPut,
    Structure::const_shared_pointer const & structure)
{
    pvStructure = PVDataCreate::getPVDataCreate()->createPVStructure(structure);
    bitSet = BitSetPtr(new BitSet(pvStructure->getNumberFields()));
    waitForConnect.signal();
}

void TestChannelPut::getDone(
    const Status& status,
    ChannelPut::shared_pointer const & channelPut,
    PVStructure::shared_pointer const & pvStructure,
    BitSet::shared_pointer const & bitSet)
{
    throw std::runtime_error("TestChannelPut::getDone should not be called");
}

void TestChannelPut::putDone(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut)
{
    TestChannelPutRequesterPtr req(putRequester.lock());
    if(!req) return;
    if(status.isOK()) {
        req->putDone();
        return;
    }
    string message = string("channel ")
      + testChannel->getChannelName()
      + " TestChannelPut::putDone  "
      + status.getMessage();
    throw std::runtime_error(message);
}

void TestChannelPut::connect()
{
    string request("value");
    PVStructurePtr pvRequest(createRequest(request));

    channelPut = testChannel->getChannel()->createChannelPut(shared_from_this(),pvRequest);
    if(!channelPut) throw std::runtime_error(testChannel->getChannelName() + " channelCreate failed ");
}

void TestChannelPut::waitConnect(double timeout)
{
    if(waitForConnect.wait(timeout)) return;
    throw std::runtime_error(testChannel->getChannelName()
        + " TestChannelPut::waitConnect failed ");
}


void TestChannelPut::put(string const & value)
{
    PVFieldPtr pvField(pvStructure->getSubField("value"));
    if(!pvField) throw std::runtime_error(testChannel->getChannelName()
         + " TestChannelPut::put no value ");
    FieldConstPtr field(pvField->getField());
    Type type(field->getType());
    if(type==scalar) {
        PVScalarPtr pvScalar(std::tr1::static_pointer_cast<PVScalar>(pvField));
        getConvert()->fromString(pvScalar,value);
        bitSet->set(pvField->getFieldOffset());
        channelPut->put(pvStructure,bitSet);
        return;
    }
    if(type==scalarArray) {
        PVScalarArrayPtr pvScalarArray(std::tr1::static_pointer_cast<PVScalarArray>(pvField));
        std::vector<string> values;
        size_t pos = 0;
        size_t n = 1;
        while(true)
        {
            size_t offset = value.find(" ",pos);
            if(offset==string::npos) {
                values.push_back(value.substr(pos));
                break;
            }
            values.push_back(value.substr(pos,offset-pos));
            pos = offset+1;
            n++;
        }
        pvScalarArray->setLength(n);
        getConvert()->fromStringArray(pvScalarArray,0,n,values,0);
        bitSet->set(pvField->getFieldOffset());
        channelPut->put(pvStructure,bitSet);
        return;
    }
    if(type==structure) {
       PVScalarPtr pvScalar(pvStructure->getSubField<PVScalar>("value.index"));
       if(pvScalar) {
          getConvert()->fromString(pvScalar,value);
          bitSet->set(pvScalar->getFieldOffset());
          channelPut->put(pvStructure,bitSet);
          return;
       }
    }
    throw std::runtime_error(testChannel->getChannelName()
        + " TestChannelPut::put not supported  type");
}

class TestChannelMonitor;
typedef std::tr1::shared_ptr<TestChannelMonitor> TestChannelMonitorPtr;

class TestChannelMonitorRequester;
typedef std::tr1::shared_ptr<TestChannelMonitorRequester> TestChannelMonitorRequesterPtr;
typedef std::tr1::weak_ptr<TestChannelMonitorRequester> TestChannelMonitorRequesterWPtr;

class TestChannelMonitorRequester
{
public:
    virtual void monitorEvent(
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet) = 0;
};

class TestChannelMonitor:
    public MonitorRequester,
    public std::tr1::enable_shared_from_this<TestChannelMonitor>
{
public:
    POINTER_DEFINITIONS(TestChannelMonitor);
    virtual string getRequesterName();
    virtual void message(string const & message, MessageType messageType) {}
    virtual void monitorConnect(
        Status const & status,
        MonitorPtr const & monitor,
        StructureConstPtr const & structure);
    virtual void monitorEvent(MonitorPtr const & monitor);
    virtual void unlisten(MonitorPtr const & monitor);
    static TestChannelMonitorPtr create(
        TestChannelMonitorRequesterPtr const &putRequester,
        TestChannelPtr const &testChannel,
        PVStructurePtr const &  pvRequest);
    void connect();
    void waitConnect(double timeout);
    void stopEvents();
private:
    TestChannelMonitor(
        TestChannelMonitorRequesterPtr const &putRequester,
        TestChannelPtr const &testChannel,
        PVStructurePtr const &  pvRequest);

    TestChannelMonitorRequesterWPtr monitorRequester;
    TestChannelPtr testChannel;
    PVStructurePtr pvRequest;
    Event waitForConnect;
    Monitor::shared_pointer channelMonitor;
};

TestChannelMonitorPtr TestChannelMonitor::create(
    TestChannelMonitorRequesterPtr const &monitorRequester,
    TestChannelPtr const &testChannel,
    PVStructurePtr const &  pvRequest)
{
    TestChannelMonitorPtr testChannelMonitor(new TestChannelMonitor(monitorRequester,testChannel,pvRequest));
    testChannelMonitor->connect();
    testChannelMonitor->waitConnect(CONNECTION_TIMEOUT);
    return testChannelMonitor;
}

TestChannelMonitor::TestChannelMonitor(
    TestChannelMonitorRequesterPtr const &monitorRequester,
    TestChannelPtr const &testChannel,
    PVStructurePtr const &  pvRequest)
    : monitorRequester(monitorRequester),
      testChannel(testChannel),
      pvRequest(pvRequest)
{
}

string TestChannelMonitor::getRequesterName() {return "TestChannelMonitor";}

void TestChannelMonitor::monitorConnect(
    Status const & status,
    MonitorPtr const & monitor,
    StructureConstPtr const & structure)
{
    waitForConnect.signal();
}


void TestChannelMonitor::monitorEvent(MonitorPtr const & monitor)
{
    TestChannelMonitorRequesterPtr req(monitorRequester.lock());
    if(!req) return;
    while(true) {
        MonitorElementPtr monitorElement = monitor->poll();
        if(!monitorElement) return;
        req->monitorEvent(monitorElement->pvStructurePtr,monitorElement->changedBitSet);
        monitor->release(monitorElement);
    }
}


void TestChannelMonitor::unlisten(MonitorPtr const & monitor)
{
}

void TestChannelMonitor::connect()
{
    channelMonitor = testChannel->getChannel()->createMonitor(shared_from_this(),pvRequest);
    if(!channelMonitor) throw std::runtime_error(testChannel->getChannelName()
         + " TestChannelMonitor::connect failed ");
}

void TestChannelMonitor::waitConnect(double timeout)
{
    if(waitForConnect.wait(timeout)) {
         channelMonitor->start();
         return;
    }
    throw std::runtime_error(testChannel->getChannelName()
       + " TestChannelMonitor::waitConnect failed ");
}

void TestChannelMonitor::stopEvents()
{
    channelMonitor->stop();
}


class TestClient;
typedef std::tr1::shared_ptr<TestClient> TestClientPtr;

class TestClient:
    public TestChannelGetRequester,
    public TestChannelPutRequester,
    public TestChannelMonitorRequester,
    public std::tr1::enable_shared_from_this<TestClient>
{
public:
    POINTER_DEFINITIONS(TestClient);
    virtual void getDone(
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet);
   virtual void putDone();
   virtual void monitorEvent(
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet);
   static TestClientPtr create(string const &channelName,PVStructurePtr const &  pvRequest);
   void connect();
   void get();
   void put(string const & value);
   void waitGet(double timeout);
   void waitPut(double timeout);
   void stopEvents();
   virtual ~TestClient() {}
private:
   TestClient(string const &channelName,PVStructurePtr const &  pvRequest);
   string channelName;
   PVStructurePtr pvRequest;
   string putValue;
   TestChannelPtr testChannel;
   TestChannelGetPtr testChannelGet;
   TestChannelPutPtr testChannelPut;
   TestChannelMonitorPtr testChannelMonitor;
   Event waitForGet;
   Event waitForPut;
};

TestClientPtr TestClient::create(string const &channelName,PVStructurePtr const & pvRequest)
{
    TestClientPtr testClient(new TestClient(channelName,pvRequest));
    testClient->connect();
    return testClient;
}

TestClient::TestClient(string const &channelName,PVStructurePtr const &  pvRequest)
   : channelName(channelName),
     pvRequest(pvRequest)
{
}

void TestClient::connect()
{
    testChannel = TestChannel::create(channelName);
    testChannelGet = TestChannelGet::create(shared_from_this(),testChannel,pvRequest);
    testChannelPut = TestChannelPut::create(shared_from_this(),testChannel);
    testChannelMonitor = TestChannelMonitor::create(shared_from_this(),testChannel,pvRequest);
}

void TestClient::getDone(
    PVStructure::shared_pointer const & pvStructure,
    BitSet::shared_pointer const & bitSet)
{
    testOk(pvStructure.get() != 0,"pvStructure not null");
    testOk(pvStructure->getSubField("value").get() != 0,"value not null");
    testOk(pvStructure->getSubField("timeStamp").get() != 0,"timeStamp not null");
    testOk(pvStructure->getSubField("alarm").get() != 0,"alarm not null");
    if (DEBUG) std::cout << testChannel->getChannelName() + " TestClient::getDone"
        << " putValue " << putValue
        << " bitSet " << *bitSet
        << " pvStructure\n" << pvStructure << "\n";
    PVScalarPtr pvScalar = pvStructure->getSubField<PVScalar>("value");
    if(pvScalar) {
        string getValue = getConvert()->toString(pvScalar);
        testOk(getValue.compare(putValue)==0,"getValue==putValue");
    }
    waitForGet.signal();
}

void TestClient::putDone()
{
    waitForPut.signal();
}

void TestClient::monitorEvent(
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet)
{
    if (DEBUG) std::cout << testChannel->getChannelName() + " TestClient::monitorEvent"
        << " bitSet " << *bitSet
        << " pvStructure\n" << pvStructure << "\n";
}

void TestClient::get()
{
    testDiag("TestClient::get %s",
        testChannel->getChannelName().c_str());
    testChannelGet->get();
    if (DEBUG) std::cout << "TestClient::get() calling waitGet\n";
    waitGet(OPERATION_TIMEOUT);
}

void TestClient::waitGet(double timeout)
{
    testOk(waitForGet.wait(timeout),
        "waitGet(%s) succeeded", testChannel->getChannelName().c_str());
}

void TestClient::put(string const & value)
{
    testDiag("TestClient::put %s := %s",
        testChannel->getChannelName().c_str(), value.c_str());
    putValue = value;
    testChannelPut->put(value);
    waitPut(OPERATION_TIMEOUT);
}

void TestClient::waitPut(double timeout)
{
    testOk(waitForPut.wait(timeout),
        "waitPut(%s) succeeded", testChannel->getChannelName().c_str());
}

void TestClient::stopEvents()
{
    testChannelMonitor->stopEvents();
}


// --------------------- TestIoc ---------------------

// Set when the IOC is running inside this process
static bool iocInProcess = false;

class TestIoc;
typedef std::tr1::shared_ptr<TestIoc> TestIocPtr;

class TestIoc
{
public:
    virtual ~TestIoc() {};
    virtual void start() = 0;
    virtual void shutdown() = 0;
};

#if HAS_DBUNITTEST
// This implementation uses the dbUnitTest API added to Base-3.16.2

class TestIocUnit :
    public TestIoc
{
public:
    TestIocUnit() {
        testDiag("IOC using dbUnitTest");
    }

    // public TestIoc
    virtual ~TestIocUnit() {}
    virtual void start();
    virtual void shutdown();
};

void TestIocUnit::start()
{
    testdbPrepare();
    testdbReadDatabase("testIoc.dbd", NULL, NULL);
    testIoc_registerRecordDeviceDriver(pdbbase);
    testdbReadDatabase("testCaProvider.db", NULL, NULL);
    eltc(0);
    testIocInitOk();
    eltc(1);
    iocInProcess = true;
}

void TestIocUnit::shutdown()
{
    iocInProcess = false;
    testIocShutdownOk();
    // FIXME: We should run testdbCleanup() here but that causes
    // Windows test-runs to fail, returning a weird status code.
    // On Linux valgrind also detects invalid reads.
}
#endif // HAS_DBUNITTEST


// This implementation starts a caRepeater and runs a softIoc from
// Base, both as separate processes, so only works on workstation
// targets. Unfortunately it isn't very reliable on some CI systems.

class TestIocSoft :
    public TestIoc,
    public epicsThreadRunable
{
public:
    TestIocSoft() {
        testDiag("IOC using system('softIoc')");
    }

    // public TestIoc
    virtual ~TestIocSoft() {}
    virtual void start();
    virtual void shutdown();

    // public epicsThreadRunable
    virtual void run();

private:
    std::tr1::shared_ptr<epicsThread> thread;
    string path;
};

void TestIocSoft::start()
{
    const char *base = getenv("EPICS_BASE");
    if (!base)
        testAbort("Environment variable $EPICS_BASE not defined");
    const char *arch = getenv("EPICS_HOST_ARCH");
    if (!arch)
        testAbort("Environment variable $EPICS_HOST_ARCH not defined");
    path = string(base) + OSI_PATH_SEPARATOR "bin" OSI_PATH_SEPARATOR +
        arch + OSI_PATH_SEPARATOR;
    epicsEnvSet("EPICS_CA_ADDR_LIST", "localhost");
    epicsEnvSet("EPICS_CA_AUTO_ADDR_LIST", "NO");

    string repeater = path + "caRepeater &";
    if (system(repeater.c_str()) != 0) {
        throw std::runtime_error("caRepeater wasn't started");
    }

    thread = std::tr1::shared_ptr<epicsThread>(new epicsThread(*this,
        "testIoc",
        epicsThreadGetStackSize(epicsThreadStackBig),
        epicsThreadPriorityLow));
    thread->start();
}

void TestIocSoft::run()
{
    string ioc = path + "softIoc -x test -d ../testCaProvider.db";
    if (system(ioc.c_str()) != 0)
        throw std::runtime_error("IOC wasn't started");
}

void TestIocSoft::shutdown()
{
    // put to record that makes IOC exit
    string channelName = "test:exit";
    string request("value");
    PVStructurePtr pvRequest(createRequest(request));
    TestClientPtr client = TestClient::create(channelName, pvRequest);
    if (!client)
        testAbort("NULL client for %s", channelName.c_str());
    client->put("1");
    client->stopEvents();
    testOk(thread->exitWait(10), "IOC shutdown");
}


void checkClient(const string &channelName, const string &putValue)
{
    string request("value,alarm,timeStamp");
    PVStructurePtr pvRequest(createRequest(request));
    TestClientPtr client = TestClient::create(channelName,pvRequest);
    if (!client)
        testAbort("NULL client for %s", channelName.c_str());
    client->put(putValue);
    client->get();
    client->stopEvents();
}

void testClientTypes(void)
{
    // When using dbUnitTest, the channel provider must be created
    // *after* the IOC has been started. That's why this is here...
    testChannelProvider = ChannelProviderRegistry::clients()->getProvider("ca");

    checkClient("DBRlongout", "0");
    checkClient("DBRlongout", "1");
    checkClient("DBRlongout", "-1");
    checkClient("DBRlongout", "32767");
    checkClient("DBRlongout", "32768");
    checkClient("DBRlongout", "-32768");
    checkClient("DBRlongout", "-32769");
    checkClient("DBRlongout", "2147483647");
    checkClient("DBRlongout", "-2147483648");
    checkClient("DBRdoubleout", "1.5");
    checkClient("DBRstringout", "test");
    checkClient("DBRbyteArray", "1 2 3");
    checkClient("DBRshortArray", "1 2 3");
    checkClient("DBRintArray", "1 2 3");
    checkClient("DBRubyteArray", "1 2 3");
    checkClient("DBRushortArray", "1 2 3");
    checkClient("DBRuintArray", "1 2 3");
    checkClient("DBRfloatArray", "1 2 3");
    checkClient("DBRdoubleArray", "1 2 3");
    checkClient("DBRstringArray", "aa bb cc");
    checkClient("DBRmbbout", "2");
    checkClient("DBRbinaryout", "1");
}

// --------------------- Late replies ---------------------
//
// A client may destroy a ChannelGet or ChannelPut while the CA reply to
// one of its requests is outstanding, and keep the channel. The provider
// must then drop that reply. Giving it to the destroyed operation is a
// use-after-free, which does not reliably fail an ordinary run of this
// program. Run it under AddressSanitizer or valgrind to see that.

class LateReplyRequester :
    public ChannelGetRequester,
    public ChannelPutRequester,
    public std::tr1::enable_shared_from_this<LateReplyRequester>
{
public:
    POINTER_DEFINITIONS(LateReplyRequester);
    virtual string getRequesterName() { return "LateReplyRequester"; }
    virtual void message(string const & message, MessageType messageType) {}

    // public ChannelGetRequester
    virtual void channelGetConnect(
        const Status& status,
        ChannelGet::shared_pointer const & channelGet,
        Structure::const_shared_pointer const & structure)
    {
        connectStatus = status;
        connected.signal();
    }
    virtual void getDone(
        const Status& status,
        ChannelGet::shared_pointer const & channelGet,
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet)
    {
        replyStatus = status;
        replied.signal();
    }

    // public ChannelPutRequester
    virtual void channelPutConnect(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut,
        Structure::const_shared_pointer const & structure)
    {
        putStructure = structure;
        connectStatus = status;
        connected.signal();
    }
    virtual void putDone(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut)
    {
        replyStatus = status;
        replied.signal();
    }
    virtual void getDone(
        const Status& status,
        ChannelPut::shared_pointer const & channelPut,
        PVStructure::shared_pointer const & pvStructure,
        BitSet::shared_pointer const & bitSet)
    {
        replyStatus = status;
        replied.signal();
    }

    ChannelGet::shared_pointer createGet(TestChannelPtr const & testChannel)
    {
        PVStructurePtr pvRequest(createRequest("value"));
        ChannelGet::shared_pointer channelGet(
            testChannel->getChannel()->createChannelGet(shared_from_this(), pvRequest));
        if (!channelGet || !waitConnect())
            testAbort("ChannelGet for %s failed",
                testChannel->getChannelName().c_str());
        return channelGet;
    }
    // A put of this ChannelPut is a put with completion: its reply
    // comes when the record has finished processing.
    ChannelPut::shared_pointer createPut(TestChannelPtr const & testChannel)
    {
        PVStructurePtr pvRequest(createRequest("record[block=true]field(value)"));
        ChannelPut::shared_pointer channelPut(
            testChannel->getChannel()->createChannelPut(shared_from_this(), pvRequest));
        if (!channelPut || !waitConnect())
            testAbort("ChannelPut for %s failed",
                testChannel->getChannelName().c_str());
        return channelPut;
    }
    void put(ChannelPut::shared_pointer const & channelPut, double value)
    {
        PVStructurePtr pvStructure(
            PVDataCreate::getPVDataCreate()->createPVStructure(putStructure));
        PVDoublePtr pvValue(pvStructure->getSubField<PVDouble>("value"));
        if (!pvValue)
            testAbort("LateReplyRequester::put needs a double value");
        pvValue->put(value);
        BitSetPtr bitSet(new BitSet(
            static_cast<uint32>(pvStructure->getNumberFields())));
        bitSet->set(static_cast<uint32>(pvValue->getFieldOffset()));
        channelPut->put(pvStructure, bitSet);
    }
    bool waitReply()
    {
        return replied.wait(OPERATION_TIMEOUT) && replyStatus.isOK();
    }
    // True if a reply has arrived since the last waitReply() or gotReply()
    bool gotReply()
    {
        return replied.tryWait();
    }
private:
    bool waitConnect()
    {
        return connected.wait(CONNECTION_TIMEOUT) && connectStatus.isOK();
    }

    Structure::const_shared_pointer putStructure;
    Event connected;
    Status connectStatus;
    Event replied;
    Status replyStatus;
};

// The provider may hold a reference for a moment longer than the test
template <class T>
bool expires(std::tr1::weak_ptr<T> const & weak)
{
    for (int i = 0; i < 100 && !weak.expired(); i++)
        epicsThreadSleep(0.1);
    return weak.expired();
}

// A put with completion to this takes a while, see testCaProvider.db.
// CA does the puts with completion of a channel one after the other.
static const char slowPut[] = "DBRslowPut.A";

// The operation and its channel are destroyed with the put reply
// outstanding. CA never delivers that reply, and the provider must not
// keep the operation or the channel for it.
void testChannelDestroyedBeforePutReply()
{
    testDiag("Channel and ChannelPut destroyed before the put reply");
    TestChannelPtr testChannel(TestChannel::create(slowPut));
    LateReplyRequester::shared_pointer requester(new LateReplyRequester());

    ChannelPut::shared_pointer channelPut(requester->createPut(testChannel));
    requester->put(channelPut, 1.0);

    ChannelPut::weak_pointer weakPut(channelPut);
    Channel::weak_pointer weakChannel(testChannel->getChannel());
    channelPut.reset();
    testChannel.reset();
    testOk(expires(weakPut) && expires(weakChannel),
        "Channel and ChannelPut destroyed");
}

void testLatePutReply()
{
    testDiag("ChannelPut destroyed before its put reply");
    TestChannelPtr testChannel(TestChannel::create(slowPut));
    LateReplyRequester::shared_pointer requester(new LateReplyRequester());

    ChannelPut::shared_pointer channelPut(requester->createPut(testChannel));
    requester->put(channelPut, 2.0);

    ChannelPut::weak_pointer weakPut(channelPut);
    channelPut.reset();
    testOk(expires(weakPut) && !requester->gotReply(),
        "ChannelPut destroyed, put reply outstanding");

    // The reply to the next put with completion on the channel arrives
    // after the late reply
    LateReplyRequester::shared_pointer nextRequester(new LateReplyRequester());
    ChannelPut::shared_pointer nextPut(nextRequester->createPut(testChannel));
    nextRequester->put(nextPut, 3.0);
    testOk(nextRequester->waitReply(), "Next put completed");
    testOk(!requester->gotReply(), "Late put reply not delivered");
}

// CA answers a get from an IOC inside this process before the request
// returns, so that reply is never late. The next two tests need an IOC
// in another process, which this program uses if TESTCAP_USE_SYSTEM is
// set. The reply is then late unless it overtakes this thread, which is
// possible but most unlikely.

void testLateGetReply()
{
    testDiag("ChannelGet destroyed before its get reply");
    if (iocInProcess) {
        testSkip(1, "Needs an IOC in another process");
        return;
    }
    TestChannelPtr testChannel(TestChannel::create("DBRdoubleout"));
    LateReplyRequester::shared_pointer requester(new LateReplyRequester());

    ChannelGet::shared_pointer channelGet(requester->createGet(testChannel));
    channelGet->get();
    channelGet.reset();

    // The reply to the next get on the channel arrives after the late reply
    LateReplyRequester::shared_pointer nextRequester(new LateReplyRequester());
    ChannelGet::shared_pointer nextGet(nextRequester->createGet(testChannel));
    nextGet->get();
    testOk(nextRequester->waitReply(), "Next get completed");
}

void testLatePutGetReply()
{
    testDiag("ChannelPut destroyed before its get reply");
    if (iocInProcess) {
        testSkip(1, "Needs an IOC in another process");
        return;
    }
    TestChannelPtr testChannel(TestChannel::create("DBRdoubleout"));
    LateReplyRequester::shared_pointer requester(new LateReplyRequester());

    ChannelPut::shared_pointer channelPut(requester->createPut(testChannel));
    channelPut->get();
    channelPut.reset();

    // The reply to the next get on the channel arrives after the late reply
    LateReplyRequester::shared_pointer nextRequester(new LateReplyRequester());
    ChannelPut::shared_pointer nextPut(nextRequester->createPut(testChannel));
    nextPut->get();
    testOk(nextRequester->waitReply(), "Next get completed");
}

void testLateReplies(void)
{
    testChannelDestroyedBeforePutReply();
    testLatePutReply();
    testLateGetReply();
    testLatePutGetReply();
}

#define TEST_CLIENT_TYPES(TestIocType) { \
    testDiag("=== " #TestIocType " ==="); \
    TestIocPtr testIoc = TestIocPtr(new TestIocType()); \
    testIoc->start(); \
    testClientTypes(); \
    testLateReplies(); \
    testIoc->shutdown(); \
}


MAIN(testCaProvider)
{
    DEBUG = (getenv("HARNESS_ACTIVE") == NULL);

    epics::pvAccess::ca::CAClientFactory::start();

    try {
#if HAS_DBUNITTEST
        // Set TESTCAP_USE_SYSTEM in environment to use other impl.
        if (!getenv("TESTCAP_USE_SYSTEM")) {
            testPlan(149);
            TEST_CLIENT_TYPES(TestIocUnit)
        } else
#endif
        if (HAS_SYSTEM) {
            testPlan(151);
            TEST_CLIENT_TYPES(TestIocSoft)
        }
        else {
            testPlan(1);
            testSkip(1, "Neither TestIoc implementation available.");
        }
    }
    catch (std::exception& e) {
        testAbort("Caught unexpected exception: %s", e.what());
    }

    // Release the CA provider now to shut down cleanly.
    testChannelProvider.reset();
    epics::pvAccess::ca::CAClientFactory::stop();

    return testDone();
}
