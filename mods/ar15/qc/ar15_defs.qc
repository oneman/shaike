/*
AR-15 mod: fields and prototypes that the stock files need before
ar15.qc is compiled. See ar15.qc for the rifles themselves.
*/

.float	ar_semi_lock;	// set after a semi-auto shot, cleared when +attack is released
.float	ar_burst_left;	// rounds still to fire in the current burst
.float	ar_burst_next;	// time the next burst round goes out

float(float wep) AR_AmmoNeeded;
string(float wep) AR_Name;
void() AR_Attack;
void() AR_WeaponFrame;
