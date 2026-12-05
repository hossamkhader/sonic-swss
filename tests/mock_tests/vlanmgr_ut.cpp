#define protected public
#include "orch.h"
#undef protected
#include "vlanmgr.h"
#include "gtest/gtest.h"
#include "mock_table.h"
#include "redisutility.h"

extern std::vector<std::string> mockCallArgs;

namespace vlanmgr_ut
{
    using namespace swss;
    using namespace std;

    struct VlanMgrTest : public ::testing::Test
    {
        shared_ptr<swss::DBConnector> m_app_db;
        shared_ptr<swss::DBConnector> m_config_db;
        shared_ptr<swss::DBConnector> m_state_db;
        shared_ptr<VlanMgr> m_vlanMgr;

        VlanMgrTest()
        {
            m_app_db = make_shared<swss::DBConnector>("APPL_DB", 0);
            m_config_db = make_shared<swss::DBConnector>("CONFIG_DB", 0);
            m_state_db = make_shared<swss::DBConnector>("STATE_DB", 0);
        }

        virtual void SetUp() override
        {
            ::testing_db::reset();
            vector<string> cfg_tables = {
                CFG_VLAN_TABLE_NAME,
                CFG_VLAN_MEMBER_TABLE_NAME,
            };
            vector<string> state_tables = {
                STATE_OPER_PORT_TABLE_NAME,
                STATE_OPER_FDB_TABLE_NAME,
                STATE_OPER_VLAN_MEMBER_TABLE_NAME,
            };
            m_vlanMgr.reset(new VlanMgr(m_config_db.get(), m_app_db.get(), m_state_db.get(),
                                        cfg_tables, state_tables));

            // Port and VLANs already exist, so members can be programmed.
            Table(m_state_db.get(), STATE_PORT_TABLE_NAME).set("Ethernet0", {{"state", "ok"}});
            Table(m_state_db.get(), STATE_VLAN_TABLE_NAME).set("Vlan10", {{"state", "ok"}});
            Table(m_state_db.get(), STATE_VLAN_TABLE_NAME).set("Vlan20", {{"state", "ok"}});
            mockCallArgs.clear();
        }

        void addMember(const string &vlan, const string &port)
        {
            Table member(m_config_db.get(), CFG_VLAN_MEMBER_TABLE_NAME);
            member.set(vlan + "|" + port, {{"tagging_mode", "untagged"}});
            m_vlanMgr->addExistingData(&member);
            m_vlanMgr->doTask();
        }

        void setOperPort(const string &port, const vector<FieldValueTuple> &fields)
        {
            Table operPort(m_state_db.get(), STATE_OPER_PORT_TABLE_NAME);
            operPort.set(port, fields);
            m_vlanMgr->addExistingData(&operPort);
            m_vlanMgr->doTask();
        }

        // PAC releases a port by deleting the field, as pacoper does with hdel.
        void clearPacRouted(const string &port)
        {
            Table operPort(m_state_db.get(), STATE_OPER_PORT_TABLE_NAME);
            operPort.hdel(port, "pac_routed");
            m_vlanMgr->addExistingData(&operPort);
            m_vlanMgr->doTask();
        }

        bool stateMember(const string &vlan, const string &port)
        {
            vector<FieldValueTuple> fields;
            return Table(m_state_db.get(), STATE_VLAN_MEMBER_TABLE_NAME).get(vlan + "|" + port, fields);
        }

        // True if a recorded shell command contains both strings. The port
        // name is matched separately because vlanmgrd quotes it inside a
        // bash -c '...' wrapper.
        static bool called(const string &needle, const string &port = "")
        {
            for (const auto &cmd : mockCallArgs)
            {
                if (cmd.find(needle) != string::npos && cmd.find(port) != string::npos)
                    return true;
            }
            return false;
        }
    };

    // PAC turns an L2 access port into a routed port (OPER_PORT pac_routed) and
    // later releases it: vlanmgrd leaves and then restores the configured VLANs.
    TEST_F(VlanMgrTest, PacRoutedPortLeavesAndRestoresVlans)
    {
        addMember("Vlan10", "Ethernet0");
        ASSERT_TRUE(stateMember("Vlan10", "Ethernet0"));

        mockCallArgs.clear();
        setOperPort("Ethernet0", {{"learn_mode", "drop"}, {"pac_routed", "true"}});
        ASSERT_TRUE(called("vlan del vid 10 dev", "Ethernet0"));
        ASSERT_FALSE(stateMember("Vlan10", "Ethernet0"));

        // A membership configured while the port is routed is only recorded.
        mockCallArgs.clear();
        addMember("Vlan20", "Ethernet0");
        ASSERT_TRUE(mockCallArgs.empty());
        ASSERT_FALSE(stateMember("Vlan20", "Ethernet0"));

        // Other OPER_PORT updates while routed change nothing.
        setOperPort("Ethernet0", {{"learn_mode", "cpu_trap"}, {"pac_routed", "true"}});
        ASSERT_FALSE(called("vlan add"));

        // Released: both configured memberships come back.
        mockCallArgs.clear();
        clearPacRouted("Ethernet0");
        ASSERT_TRUE(called("vlan add vid 10 dev", "Ethernet0"));
        ASSERT_TRUE(called("vlan add vid 20 dev", "Ethernet0"));
        ASSERT_TRUE(stateMember("Vlan10", "Ethernet0"));
        ASSERT_TRUE(stateMember("Vlan20", "Ethernet0"));
    }

    // A membership deleted from CONFIG_DB while the port is routed is not
    // restored when PAC releases the port.
    TEST_F(VlanMgrTest, PacRoutedPortForgetsDeletedMembership)
    {
        addMember("Vlan10", "Ethernet0");
        setOperPort("Ethernet0", {{"pac_routed", "true"}});

        Table member(m_config_db.get(), CFG_VLAN_MEMBER_TABLE_NAME);
        member.del("Vlan10|Ethernet0");
        auto consumer = dynamic_cast<Consumer *>(m_vlanMgr->getExecutor(CFG_VLAN_MEMBER_TABLE_NAME));
        consumer->addToSync(KeyOpFieldsValuesTuple{"Vlan10|Ethernet0", DEL_COMMAND, {}});
        m_vlanMgr->doTask();

        mockCallArgs.clear();
        clearPacRouted("Ethernet0");
        ASSERT_FALSE(called("vlan add vid 10"));
        ASSERT_FALSE(stateMember("Vlan10", "Ethernet0"));
    }
}
