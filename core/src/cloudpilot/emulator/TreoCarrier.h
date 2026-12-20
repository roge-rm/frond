#ifndef _TREO_CARRIER_H_
#define _TREO_CARRIER_H_

// Treo 180 and 180g: RAM CarrierList and CarrierSettings for the Frond network 001-01, so the
// stock "Wireless" number dials a data call. Each is made only when no RAM copy is there.
// Calls into Palm OS, so only with the UI initialized.
void InstallTreoCarrierRecords();

// After InstallTreoCarrierRecords made them, sends the Network panel the HotSync notify once, so
// it sets NetLib up for its current service. Called from EvtGetEvent; does nothing otherwise.
void NotifyTreoNetworkPanel();

#endif  // _TREO_CARRIER_H_
