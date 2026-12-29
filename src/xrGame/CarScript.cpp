#include "StdAfx.h"
#include "pch_script.h"
#include "alife_space.h"
#include "Car.h"
#include "CarWeapon.h"
#include "script_game_object.h"

using namespace luabind;

#pragma optimize("s",on)
void CCar::script_register(lua_State *L)
{
	module(L)
	[
		class_<CCar,bases<CGameObject,CHolderCustom> >("CCar")
			.enum_("wpn_action")
				[
					value("eWpnDesiredDir",							int(CCarWeapon::eWpnDesiredDir)),
					value("eWpnDesiredPos",							int(CCarWeapon::eWpnDesiredPos)),
					value("eWpnActivate",							int(CCarWeapon::eWpnActivate)),
					value("eWpnFire",								int(CCarWeapon::eWpnFire)),
					value("eWpnAutoFire",							int(CCarWeapon::eWpnAutoFire)),
					value("eWpnToDefaultDir",						int(CCarWeapon::eWpnToDefaultDir))
				]
		.def("Action",			&CCar::Action)
//		.def("SetParam",		(void (CCar::*)(int,Fvector2)) &CCar::SetParam)
		.def("SetParam",		(void (CCar::*)(int,Fvector)) &CCar::SetParam)
		.def("CanHit",			&CCar::WpnCanHit)
		.def("FireDirDiff",		&CCar::FireDirDiff)
		.def("IsObjectVisible",	&CCar::isObjectVisible)
		.def("HasWeapon",		&CCar::HasWeapon)
		.def("CurrentVel",		&CCar::CurrentVel)
		.def("GetfHealth",		&CCar::GetfHealth)
		.def("SetfHealth",		&CCar::SetfHealth)
		.def("SetExplodeTime",	&CCar::SetExplodeTime)
		.def("ExplodeTime",		&CCar::ExplodeTime)
		.def("CarExplode",		&CCar::CarExplode)
		.def("actor_owner",		&CCar::OwnerActor)
		.def("IsEngineOn",		+[](CCar* car){return car->b_engine_on;})

		// НПС-пассажиры (см. CarPassengers.h)
		.def("passenger_seats_count",		+[](CCar* car) { return car->Passengers().Count(); })
		.def("passenger_seat_occupied",		+[](CCar* car, u16 seat) { return car->Passengers().Occupied(seat); })
		.def("first_free_passenger_seat",	+[](CCar* car)
		{
			u16 const seat = car->Passengers().FirstFree();
			return (seat == u16(-1)) ? -1 : int(seat);
		})
		.def("board_nearby_stalkers",		+[](CCar* car) { return car->Passengers().BoardNearby(); })
		.def("detach_all_passengers",		+[](CCar* car) { car->Passengers().DetachAll(); })
		.def("passenger",					+[](CCar* car, u16 seat) -> CScriptGameObject*
			{
				CGameObject* object = car->Passengers().Passenger(seat);
				return object ? object->lua_game_object() : nullptr;
			})
			
		// FX: [AIW]
		.def("add_fuel",			&CCar::AddFuel)
		.def_readwrite("fuel",		&CCar::m_fuel)
		.def_readwrite("fuel_tank",	&CCar::m_fuel_tank)

		.def(constructor<>())
	];
}