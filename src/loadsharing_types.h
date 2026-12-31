#ifndef _LOADSHARING_TYPES_H
#define _LOADSHARING_TYPES_H

#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>

// Forward declarations
class LoadSharingPeerStatus;
class LoadSharingPeer;
class LoadSharingAllocation;
class LoadSharingGroupState;
struct DiscoveredPeer;

/**
 * @brief Coerce a loadsharing_role JSON value to bool.
 *
 * Accepts both the current wire format (a plain bool) and the pre-alpha
 * string encoding ("", "controller", "member") so a legacy-spelled value --
 * already persisted on a device from before that field became a bool, or
 * sent by an old client/peer -- normalizes to the exact role it always
 * meant. This matters because ArduinoJson's JsonVariant::as<bool>() returns
 * true for any string value (including "" and "controller"), so reading a
 * legacy value with a plain .as<bool>() would read every existing
 * controller as a member.
 *
 * @param v The loadsharing_role field's JsonVariant (may be absent/null).
 * @return true for member, false for controller.
 *
 * Defined in app_config.cpp, not loadsharing_types.cpp -- see the comment
 * there.
 */
bool loadSharingRoleFromJson(JsonVariant v);

/**
 * @brief Minimal peer status snapshot used for load sharing allocation decisions.
 *
 * This matches the LoadSharingPeerStatus schema from api.yml.
 */
class LoadSharingPeerStatus {
private:
  double _amp;           // Measured current (amps)
  double _voltage;       // Measured voltage (volts)
  double _pilot;         // Current pilot setpoint (amps)
  uint8_t _vehicle;      // 1 if vehicle connected, else 0
  uint8_t _state;        // EVSE state code (J1772 state)
  double _min_current;   // EVSE minimum current (amps)
  double _max_current;   // EVSE configured maximum current (amps)
  int _priority;         // Node-local load sharing priority
  uint32_t _config_version;  // Config version for sync detection
  String _config_hash;   // Config hash for mismatch detection

public:
  LoadSharingPeerStatus() :
    _amp(0.0),
    _voltage(0.0),
    _pilot(0.0),
    _vehicle(0),
    _state(0),
    _min_current(0.0),
    _max_current(0.0),
    _priority(0),
    _config_version(0),
    _config_hash("")
  {}

  // Accessors
  // As reported on /status and /ws, i.e. scaled by AMPS_SCALE_FACTOR (mA)
  double getAmp() const { return _amp; }
  void setAmp(double value) { _amp = value; }

  double getVoltage() const { return _voltage; }
  void setVoltage(double value) { _voltage = value; }

  double getPilot() const { return _pilot; }
  void setPilot(double value) { _pilot = value; }

  uint8_t getVehicle() const { return _vehicle; }
  void setVehicle(uint8_t value) { _vehicle = value; }

  uint8_t getState() const { return _state; }
  void setState(uint8_t value) { _state = value; }

  double getMinCurrent() const { return _min_current; }
  void setMinCurrent(double value) { _min_current = value; }

  double getMaxCurrent() const { return _max_current; }
  void setMaxCurrent(double value) { _max_current = value; }

  int getPriority() const { return _priority; }
  void setPriority(int value) { _priority = value; }

  uint32_t getConfigVersion() const { return _config_version; }
  void setConfigVersion(uint32_t value) { _config_version = value; }

  String getConfigHash() const { return _config_hash; }
  void setConfigHash(const String& value) { _config_hash = value; }
};

/**
 * @brief Represents a discovered or configured peer in the load sharing group.
 *
 * This matches the LoadSharingPeer schema from api.yml with additional
 * runtime tracking fields.
 */
class LoadSharingPeer {
private:
  String _id;            // Stable device id (e.g., "openevse-a7d4")
  String _name;          // mDNS instance/hostname if available
  String _host;          // Hostname or IP address used to reach the peer
  String _ip;            // Current resolved IP address
  String _url;           // Full URL (http://hostname:port)
  String _version;       // Firmware version if available
  bool _online;          // Is peer currently reachable?
  bool _joined;          // Is peer a member of the load sharing group?
  unsigned long _last_seen;  // millis() timestamp of last successful contact
  LoadSharingPeerStatus _status;  // Latest status snapshot
  uint16_t _port;        // Service port (from mDNS or default)
  int _priority;         // Controller-managed load sharing priority (persisted)
  double _min_current;   // Normal per-EVSE minimum (learned from peer /config)
  double _max_current;   // Normal per-EVSE maximum (learned from peer /config)

public:
  LoadSharingPeer() :
    _id(""),
    _name(""),
    _host(""),
    _ip(""),
    _url(""),
    _version(""),
    _online(false),
    _joined(false),
    _last_seen(0),
    _status(),
    _port(0),
    _priority(0),
    _min_current(0.0),
    _max_current(0.0)
  {}

  LoadSharingPeer(const String& host_) :
    _id(""),
    _name(""),
    _host(host_),
    _ip(""),
    _url(""),
    _version(""),
    _online(false),
    _joined(false),
    _last_seen(0),
    _status(),
    _port(0),
    _priority(0),
    _min_current(0.0),
    _max_current(0.0)
  {}

  // Accessors
  String getId() const { return _id; }
  void setId(const String& value) { _id = value; }

  String getName() const { return _name; }
  void setName(const String& value) { _name = value; }

  String getHost() const { return _host; }
  void setHost(const String& value) { _host = value; }

  // Normalized host key used by poller connection map.
  String getHostPort() const { return _host; }

  String getIp() const { return _ip; }
  void setIp(const String& value) { _ip = value; }

  String getUrl() const { return _url; }
  void setUrl(const String& value) { _url = value; }

  String getVersion() const { return _version; }
  void setVersion(const String& value) { _version = value; }

  bool isOnline() const { return _online; }
  void setOnline(bool value) { _online = value; }

  bool isJoined() const { return _joined; }
  void setJoined(bool value) { _joined = value; }

  unsigned long getLastSeen() const { return _last_seen; }
  void setLastSeen(unsigned long value) { _last_seen = value; }

  LoadSharingPeerStatus& getStatus() { return _status; }
  const LoadSharingPeerStatus& getStatus() const { return _status; }
  void setStatus(const LoadSharingPeerStatus& value) { _status = value; }

  uint16_t getPort() const { return _port; }
  void setPort(uint16_t value) { _port = value; }

  int getPriority() const { return _priority; }
  void setPriority(int value) { _priority = value; }

  double getMinCurrent() const { return _min_current; }
  void setMinCurrent(double value) { _min_current = value; }

  double getMaxCurrent() const { return _max_current; }
  void setMaxCurrent(double value) { _max_current = value; }
};

/**
 * @brief Per-member current allocation result from the allocation algorithm.
 *
 * This matches the LoadSharingAllocation schema from api.yml.
 */
class LoadSharingAllocation {
private:
  String _id;            // Member id (device_id)
  double _target_current; // Allocated current (amps)
  String _reason;        // Human-readable reason for allocation (e.g., "equal_share", "offline")

public:
  LoadSharingAllocation() :
    _id(""),
    _target_current(0.0),
    _reason("")
  {}

  LoadSharingAllocation(const String& id_, double target_current_, const String& reason_ = "") :
    _id(id_),
    _target_current(target_current_),
    _reason(reason_)
  {}

  // Accessors
  String getId() const { return _id; }
  void setId(const String& value) { _id = value; }

  double getTargetCurrent() const { return _target_current; }
  void setTargetCurrent(double value) { _target_current = value; }

  String getReason() const { return _reason; }
  void setReason(const String& value) { _reason = value; }
};

/**
 * @brief Runtime state for the load sharing group.
 *
 * This is the in-memory representation used by the allocation algorithm
 * and status reporting. Includes both configured peers and computed allocations.
 */
class LoadSharingGroupState {
public:
  /**
   * @brief Callback type for peer list change notifications.
   * Called when peers are added, removed, or change online status.
   */
  typedef void (*PeerChangeCallback)();

private:
  // Configuration (from app_config)
  bool _enabled;         // Is load sharing enabled?
  String _group_id;      // Group identifier
  double _group_max_current; // Total circuit limit (amps)
  double _safety_factor; // Safety multiplier (0-1)

  // Peer list - the authoritative merged list of active group members
  // Populated from persistence and updated with discovery results
  std::vector<LoadSharingPeer> _peers;

  // Computed allocations (result of allocation algorithm)
  std::vector<LoadSharingAllocation> _allocations;

  // Runtime status
  unsigned long _computed_at;    // millis() timestamp of last allocation computation
  bool _failsafe_active;         // Is failsafe mode currently active?
  uint8_t _online_count;         // Number of peers currently online
  uint8_t _offline_count;        // Number of peers currently offline
  unsigned long _last_allocation_received_ms; // Last allocation heartbeat from controller
  bool _config_consistent;       // Are all peer configs consistent?
  std::vector<String> _config_issues; // List of detected config mismatches

  // Peer change notification
  PeerChangeCallback _onPeerChange;

  /**
   * @brief Notify listeners that the peer list has changed.
   */
  void notifyPeerChange();

  /**
   * @brief Add the local device as the first peer in _peers.
   * Called automatically by loadGroupPeers(). Idempotent.
   */
  void addLocalPeer();

public:
  LoadSharingGroupState() :
    _enabled(false),
    _group_id(""),
    _group_max_current(0.0),
    _safety_factor(1.0),
    _peers(),
    _allocations(),
    _computed_at(0),
    _failsafe_active(false),
    _online_count(0),
    _offline_count(0),
    _last_allocation_received_ms(0),
    _config_consistent(true),
    _config_issues(),
    _onPeerChange(nullptr)
  {}

  // Accessors
  bool isEnabled() const { return _enabled; }
  void setEnabled(bool value) { _enabled = value; }

  /**
   * @brief True when this node is acting as the load sharing controller.
   */
  bool isController() const;

  /**
   * @brief True when this node is managed by a remote controller.
   */
  bool isMember() const;

  /**
   * @brief Transition this node to member role.
   */
  void becomeMember(const String& controllerHost);

  /**
   * @brief Reset role-related state back to standalone mode.
   */
  void resetRole();

  /**
   * @brief Evaluate member-side controller connectivity and failsafe state.
   */
  void checkMemberFailsafe();

  String getGroupId() const { return _group_id; }
  void setGroupId(const String& value) { _group_id = value; }

  double getGroupMaxCurrent() const { return _group_max_current; }
  void setGroupMaxCurrent(double value) { _group_max_current = value; }

  double getSafetyFactor() const { return _safety_factor; }
  void setSafetyFactor(double value) { _safety_factor = value; }

  std::vector<LoadSharingPeer>& getPeers() { return _peers; }
  const std::vector<LoadSharingPeer>& getPeers() const { return _peers; }

  std::vector<LoadSharingAllocation>& getAllocations() { return _allocations; }
  const std::vector<LoadSharingAllocation>& getAllocations() const { return _allocations; }

  unsigned long getComputedAt() const { return _computed_at; }
  void setComputedAt(unsigned long value) { _computed_at = value; }

  bool isFailsafeActive() const { return _failsafe_active; }
  void setFailsafeActive(bool value) { _failsafe_active = value; }

  unsigned long getLastAllocationReceived() const { return _last_allocation_received_ms; }
  void recordAllocationReceived() { _last_allocation_received_ms = millis(); }

  uint8_t getOnlineCount() const { return _online_count; }
  void setOnlineCount(uint8_t value) { _online_count = value; }

  uint8_t getOfflineCount() const { return _offline_count; }
  void setOfflineCount(uint8_t value) { _offline_count = value; }

  bool isConfigConsistent() const { return _config_consistent; }
  void setConfigConsistent(bool value) { _config_consistent = value; }

  std::vector<String>& getConfigIssues() { return _config_issues; }
  const std::vector<String>& getConfigIssues() const { return _config_issues; }

  /**
   * @brief Get peer by host (hostname or IP).
   * @return Pointer to peer if found, nullptr otherwise.
   */
  LoadSharingPeer* getPeerByHost(const String& host) {
    for (auto& peer : _peers) {
      if (peer.getHost() == host) {
        return &peer;
      }
    }
    return nullptr;
  }

  /**
   * @brief Get peer by device id.
   * @return Pointer to peer if found, nullptr otherwise.
   */
  LoadSharingPeer* getPeerById(const String& id) {
    for (auto& peer : _peers) {
      if (peer.getId() == id) {
        return &peer;
      }
    }
    return nullptr;
  }

  /**
   * @brief Get the local device's peer entry (always first in _peers).
   * @return Pointer to the local peer, or nullptr before loadGroupPeers().
   */
  LoadSharingPeer* getLocalPeer() {
    for (auto& peer : _peers) {
      if (isLocalHost(peer.getHost())) {
        return &peer;
      }
    }
    return nullptr;
  }

  /**
   * @brief Add or update a peer in the group.
   * @return true if peer was added, false if updated.
   */
  bool addOrUpdatePeer(const LoadSharingPeer& peer) {
    LoadSharingPeer* existing = getPeerByHost(peer.getHost());
    if (existing) {
      // Update existing peer
      existing->setId(peer.getId());
      existing->setName(peer.getName());
      existing->setIp(peer.getIp());
      existing->setVersion(peer.getVersion());
      existing->setOnline(peer.isOnline());
      existing->setLastSeen(peer.getLastSeen());
      existing->setStatus(peer.getStatus());
      return false;
    } else {
      // Add new peer
      _peers.push_back(peer);
      return true;
    }
  }

  /**
   * @brief Remove a peer by host.
   * @return true if peer was removed, false if not found.
   */
  bool removePeer(const String& host) {
    for (auto it = _peers.begin(); it != _peers.end(); ++it) {
      if (it->getHost() == host) {
        _peers.erase(it);
        return true;
      }
    }
    return false;
  }

  /**
   * @brief Update online/offline counts based on peer status.
   */
  void updateCounts() {
    _online_count = 0;
    _offline_count = 0;
    for (const auto& peer : _peers) {
      // Only peers that have joined the group count toward the group status;
      // discovered-but-not-joined peers are ignored.
      if (!peer.isJoined()) {
        continue;
      }
      if (peer.isOnline()) {
        _online_count++;
      } else {
        _offline_count++;
      }
    }
  }

  /**
   * @brief Clear all allocations.
   */
  void clearAllocations() {
    _allocations.clear();
  }

  /**
   * @brief Get allocation for a specific peer by device id.
   * @return Pointer to allocation if found, nullptr otherwise.
   */
  LoadSharingAllocation* getAllocationById(const String& id) {
    for (auto& alloc : _allocations) {
      if (alloc.getId() == id) {
        return &alloc;
      }
    }
    return nullptr;
  }

  // =========================================================================
  // Peer change notification
  // =========================================================================

  /**
   * @brief Register a callback for peer list changes.
   * Called when peers are added, removed, or change online/offline status.
   * Typically used to wake the peer poller task.
   */
  void setOnPeerChange(PeerChangeCallback cb) { _onPeerChange = cb; }

  // =========================================================================
  // Discovery integration
  // =========================================================================

  /**
   * @brief Called by discovery task after each mDNS query completes.
   * Updates online/offline status and IP addresses for group peers
   * based on discovery results, then notifies the peer poller.
   * @param discoveredPeers Peers found by this mDNS query cycle
   */
  void onDiscoveryComplete(const std::vector<struct DiscoveredPeer>& discoveredPeers);

  // =========================================================================
  // Group peer management (persisted to LittleFS)
  // =========================================================================

  /**
   * @brief Add a peer to the group.
   * Also creates an entry in the active peer list and notifies listeners.
   * @param hostname Hostname or IP address of the peer
   * @return true if added successfully, false if already exists
   */
  bool addGroupPeer(const String& hostname);

  /**
   * @brief Remove a peer from the group.
   * Also removes from the active peer list and notifies listeners.
   * @param hostname Hostname or IP address of the peer
   * @return true if removed successfully, false if not found
   */
  bool removeGroupPeer(const String& hostname);

  /**
   * @brief Remove the group's single remote peer, whatever it is keyed by.
   *
   * A member has exactly one joined remote peer: its controller. That entry is
   * created from loadsharing_controller_host but discovery may later re-key it
   * under the mDNS hostname it advertises, so removing it by the configured
   * spelling is an unreliable (and silent) no-op. Leaving the group therefore
   * resolves the entry structurally instead of by host string.
   *
   * @return true if a joined remote peer was found and removed
   */
  bool removeSoleRemoteGroupPeer();

  /**
   * @brief Merge a peer entry that has just learned its device id.
   *
   * A manually-added peer starts with no id, so it cannot be deduplicated
   * against a discovery entry for the same device until its id arrives (see
   * LoadSharingPeerPoller::fetchPeerConfig). Once it does, this collapses the
   * two rows into one: the joined flag and controller-managed priority win, while
   * the surviving row keeps its own host/url because those are known to reach the
   * device (a /config fetch against them just succeeded), unlike the discovered
   * addressing which may not resolve from here.
   *
   * The id also identifies a peer that turns out to be this device added under an
   * address isLocalHost() does not recognise; such an entry is dropped.
   *
   * @param host Host key of the peer whose id was just set
   * @return true if the entry was merged away or dropped as self
   */
  bool reconcilePeerId(const String& host);

  /**
   * @brief Set the controller-managed priority for a peer (by host).
   * Persists the peer list and notifies listeners so the allocation recomputes.
   * The local controller is a normal entry, so its own priority is set the same
   * way. Lower value = higher priority.
   * @param hostname Hostname or IP address of the peer (or the local host)
   * @param priority New priority value
   * @return true if the peer was found and updated, false otherwise
   */
  bool setPeerPriority(const String& hostname, int priority);

  /**
   * @brief Check if a hostname refers to the local device.
   * Compares against esp_hostname, esp_hostname + ".local", and device ID.
   * @param hostname Hostname, mDNS name, or device ID to check
   * @return true if it matches the local device
   */
  bool isLocalHost(const String& hostname) const;

  /**
   * @brief True once discovery has nothing left to find for this group:
   * there is at least one joined remote member, and every one of them is
   * online with a known device id. LoadSharingDiscoveryTask then browses at
   * its slow interval instead of every few seconds (#33 in the crash
   * service: each browse briefly holds several copies of every peer, which a
   * no-PSRAM board in a full group cannot always afford).
   */
  bool isSettled() const;

  /**
   * @brief Get the local device's mDNS hostname (e.g., "openevse-abcd.local").
   */
  String getLocalHostname() const;

  /**
   * @brief Load group peers from LittleFS.
   * Also populates the active peer list from loaded hostnames.
   * @return true if loaded successfully
   */
  bool loadGroupPeers();

  /**
   * @brief Save group peers to LittleFS.
   * @return true if saved successfully
   */
  bool saveGroupPeers();

  /**
   * @brief Unified peer info for API responses.
   */
  struct PeerInfo {
    String id;          // Device ID (from TXT records or empty string)
    String name;        // Display name (hostname without .local)
    String url;         // Full URL (http://hostname:port)
    String hostname;    // Full hostname
    String ipAddress;   // IP address
    bool online;        // True if discovered via mDNS
    bool joined;        // True if in group
    bool isLocal;       // True if this is the local device (default: false)
  };

  /**
   * @brief Get unified peer list (discovered + group offline peers + local node).
   * The local node is always included first with joined=true; its online status
   * follows the running web listener.
   * Helper for GET /loadsharing/peers endpoint.
   *
   * @param includeDiscovered Include mDNS-discovered peers (default: true)
   * @param includeGroup Include manually-added group peers (default: true)
   * @return Vector of peer info with online/joined status
   */
  std::vector<PeerInfo> getAllPeers(bool includeDiscovered = true, bool includeGroup = true) const;
};

/**
 * @brief Global instance of the load sharing group state
 */
extern LoadSharingGroupState loadSharingGroupState;

#endif // _LOADSHARING_TYPES_H
