#ifndef _TREO_CARRIER_H_
#define _TREO_CARRIER_H_

// Treo 180 and 180g: RAM CarrierList and CarrierSettings for the Frond network 001-01, so the
// stock "Wireless" number dials a data call. Made only as a pair: when the user has a list or
// settings of their own, neither is added.
// Calls into Palm OS, so only with the UI initialized.
void InstallTreoCarrierRecords();

// After InstallTreoCarrierRecords made them, sends the Network panel the HotSync notify once, so
// it sets NetLib up for its current service. Called from EvtGetEvent; does nothing otherwise.
void NotifyTreoNetworkPanel();

// Drops a pending notify, on reset and session load, so it never reaches another session.
void ResetTreoCarrierNotify();

#endif  // _TREO_CARRIER_H_
