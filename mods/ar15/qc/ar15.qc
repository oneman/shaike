/*
===============================================================================

AR-15 RIFLES

Every weapon slot except the rocket launcher (7) is an AR-15 variant that
fires nails. They all feed from the nail pool; the rocket launcher still
uses rockets.

  slot  item bit             rifle              mode       ammo  dmg  rate
  1     IT_AXE               AR Pistol          semi       free   10  0.30s
  2     IT_SHOTGUN           Carbine            semi       1      15  0.15s
  3     IT_SUPER_SHOTGUN     Burst Rifle        3-burst    1/rd   13  0.07s/rd, 0.45s
  4     IT_NAILGUN           Full-Auto SBR      auto       1       9  0.09s
  5     IT_SUPER_NAILGUN     Heavy Barrel       auto       2      20  0.12s
  6     IT_GRENADE_LAUNCHER  DMR                semi       3      50  0.70s
  8     IT_LIGHTNING         Flechette          semi       4    6x8  0.60s

Semi-auto weapons need the trigger released between shots. Spread is the
random offset added to the unit aim vector along v_right and v_up.

===============================================================================
*/

// fields and prototypes are in ar15_defs.qc

// AR_Spec fills these for the weapon in self.weapon
float	ar_damage;	// damage per nail
float	ar_speed;	// nail speed
float	ar_spread;	// spread factor
float	ar_cost;	// nails used per trigger pull (per round for burst)
float	ar_pellets;	// nails per shot
float	ar_delay;	// time until the weapon can fire again
float	ar_mode;	// AR_SEMI, AR_AUTO or AR_BURST
float	ar_heavy;	// 1 = big nail model and superspike impact

float	AR_SEMI		= 0;
float	AR_AUTO		= 1;
float	AR_BURST	= 2;

float	AR_BURST_ROUNDS	= 3;
float	AR_BURST_GAP	= 0.07;

void(float dmg, float spd, float spr, float cost, float pellets, float delay, float mode, float heavy) AR_Set =
{
	ar_damage = dmg;
	ar_speed = spd;
	ar_spread = spr;
	ar_cost = cost;
	ar_pellets = pellets;
	ar_delay = delay;
	ar_mode = mode;
	ar_heavy = heavy;
};

/*
============
AR_Spec

Returns FALSE for weapons that are not rifles (the rocket launcher)
============
*/
float(float wep) AR_Spec =
{
	//              dmg  speed spread cost pel delay mode      heavy
	if (wep == IT_AXE)
		AR_Set (10, 1000, 0.025, 0, 1, 0.30, AR_SEMI, 0);
	else if (wep == IT_SHOTGUN)
		AR_Set (15, 1500, 0.010, 1, 1, 0.15, AR_SEMI, 0);
	else if (wep == IT_SUPER_SHOTGUN)
		AR_Set (13, 1500, 0.015, 1, 1, 0.45, AR_BURST, 0);
	else if (wep == IT_NAILGUN)
		AR_Set (9,  1200, 0.040, 1, 1, 0.09, AR_AUTO, 0);
	else if (wep == IT_SUPER_NAILGUN)
		AR_Set (20, 1200, 0.030, 2, 1, 0.12, AR_AUTO, 1);
	else if (wep == IT_GRENADE_LAUNCHER)
		AR_Set (50, 2500, 0,     3, 1, 0.70, AR_SEMI, 1);
	else if (wep == IT_LIGHTNING)
		AR_Set (8,  1100, 0.080, 4, 6, 0.60, AR_SEMI, 0);
	else
		return FALSE;
	return TRUE;
};

/*
============
AR_AmmoNeeded

Nails needed to switch to or keep firing a weapon. Rocket launcher uses rockets.
============
*/
float(float wep) AR_AmmoNeeded =
{
	if (!AR_Spec (wep))
		return 1;
	return ar_cost;
};

string(float wep) AR_Name =
{
	if (wep == IT_AXE)			return "AR Pistol";
	if (wep == IT_SHOTGUN)			return "AR-15 Carbine";
	if (wep == IT_SUPER_SHOTGUN)		return "AR-15 Burst Rifle";
	if (wep == IT_NAILGUN)			return "AR-15 Full-Auto SBR";
	if (wep == IT_SUPER_NAILGUN)		return "AR-15 Heavy Barrel";
	if (wep == IT_GRENADE_LAUNCHER)		return "AR-15 DMR";
	if (wep == IT_LIGHTNING)		return "AR-15 Flechette";
	if (wep == IT_ROCKET_LAUNCHER)		return "Rocket Launcher";
	return "";
};

/*
============
AR_ShootNails

Fires one shot of the current rifle. AR_Spec must have been called.
============
*/
void() AR_ShootNails =
{
	local vector	aimdir, dir, org;
	local float	i;

	makevectors (self.v_angle);
	aimdir = aim (self, 1000);
	org = self.origin + '0 0 16';

	i = 0;
	while (i < ar_pellets)
	{
		dir = aimdir + crandom()*ar_spread*v_right + crandom()*ar_spread*v_up;
		dir = normalize (dir);
		launch_spike (org, dir);
		newmis.velocity = dir * ar_speed;
		newmis.nail_damage = ar_damage;
		if (ar_heavy)
		{
			newmis.touch = superspike_touch;
			setmodel (newmis, "progs/s_spike.mdl");
			setsize (newmis, VEC_ORIGIN, VEC_ORIGIN);
		}
		i = i + 1;
	}

	if (ar_heavy)
		sound (self, CHAN_WEAPON, "weapons/spike2.wav", 1, ATTN_NORM);
	else
		sound (self, CHAN_WEAPON, "weapons/rocket1i.wav", 1, ATTN_NORM);

	self.currentammo = self.ammo_nails = self.ammo_nails - ar_cost;
	if (self.weapon == IT_AXE)
		self.currentammo = self.ammo_nails = self.ammo_nails + ar_cost;	// pistol is free

	self.effects = self.effects | EF_MUZZLEFLASH;
	if (ar_heavy)
		self.punchangle_x = -3;
	else
		self.punchangle_x = -1.5;
};

/*
============
AR_Attack

Called from W_Attack for every slot except the rocket launcher.
============
*/
void() AR_Attack =
{
	AR_Spec (self.weapon);

	if (ar_mode == AR_SEMI && self.ar_semi_lock)
		return;		// release the trigger first

	if (self.weapon != IT_AXE && self.ammo_nails < ar_cost)
	{
		self.weapon = W_BestWeapon ();
		W_SetCurrentAmmo ();
		return;
	}

	player_shot1 ();
	AR_ShootNails ();
	self.attack_finished = time + ar_delay;

	if (ar_mode == AR_SEMI)
		self.ar_semi_lock = 1;
	else if (ar_mode == AR_BURST)
	{
		self.ar_burst_left = AR_BURST_ROUNDS - 1;
		self.ar_burst_next = time + AR_BURST_GAP;
	}
};

/*
============
AR_WeaponFrame

Called every player frame before the attack check: releases the semi-auto
lock and fires the remaining rounds of a burst.
============
*/
void() AR_WeaponFrame =
{
	if (!self.button0)
		self.ar_semi_lock = 0;

	if (self.ar_burst_left <= 0 || time < self.ar_burst_next)
		return;

	if (self.weapon != IT_SUPER_SHOTGUN || self.health <= 0)
	{
		self.ar_burst_left = 0;
		return;
	}

	AR_Spec (self.weapon);
	if (self.ammo_nails < ar_cost)
	{
		self.ar_burst_left = 0;
		return;
	}

	AR_ShootNails ();
	self.ar_burst_left = self.ar_burst_left - 1;
	self.ar_burst_next = time + AR_BURST_GAP;
};
