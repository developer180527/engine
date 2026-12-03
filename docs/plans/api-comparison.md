---
status: plan
covers:
  - include/eng/
  - src/runtime/scripting/lua_bindings.h
---
# Our API next to five other engines

The same ten small tasks, 2026-12-03. Our lines come from the headers and
`lua_bindings.h`; the others are short sketches, not compiled. "none" means the
engine has no call for it.

Versions looked at: Unity 6, Unreal 5.8, Godot 4.7, Bevy 0.20, Defold.

## 1. Spawn something from a template
| Engine | Code |
|---|---|
| Unity | `Instantiate(prefab, pos, rot);` |
| Unreal | `GetWorld()->SpawnActor<AEnemy>(EnemyClass, Pos, Rot);` |
| Godot | `var e = enemy_scene.instantiate(); add_child(e)` |
| Bevy | `commands.spawn((Enemy, Transform::from_translation(pos)));` |
| Defold | `factory.create("#enemy", pos)` |
| Ours, C | `engCloneEntity(w, template, "enemy", &e);` then set its Transform |
| Ours, Lua | `World.create("enemy")`: empty, with a Transform; no template, no components |

## 2. Move it each frame
| Engine | Code |
|---|---|
| Unity | `transform.position += v * Time.deltaTime;` |
| Unreal | `AddActorWorldOffset(V * DeltaSeconds);` |
| Godot | `position += v * delta` |
| Bevy | `for mut t in &mut query { t.translation += v * time.delta_secs(); }` |
| Defold | `go.set_position(go.get_position() + v * dt)` |
| Ours, C++ | `q.each([&](auto& b) { auto t = b.template column<0>(); for (...) t[i].position.x += v * dt; });` |
| Ours, Lua | `local t = self.entity:getTransform(); t.position.x = t.position.x + v*dt; self.entity:setTransform(t)` |

## 3. Act on a button
| Engine | Code |
|---|---|
| Unity | `if (jump.WasPressedThisFrame()) Jump();` |
| Unreal | `Input->BindAction(JumpAction, ETriggerEvent::Started, this, &AHero::Jump);` |
| Godot | `if Input.is_action_just_pressed("jump"): jump()` |
| Bevy | `if keys.just_pressed(KeyCode::Space) { .. }`: keys; named actions are an add-on |
| Defold | `if action_id == hash("jump") and action.pressed then .. end` |
| Ours, C | `EngActionState a = ENG_INIT(EngActionState); engGetActionState(w, "Jump", &a); if (a.pressed) ..` |
| Ours, Lua | `if self.entity:intentPressed(..)`, or `Input.keyPressed("Space")` |

## 4. Two things hit each other
| Engine | Code |
|---|---|
| Unity | `void OnCollisionEnter(Collision c) { .. }` |
| Unreal | `Mesh->OnComponentHit.AddDynamic(this, &AEnemy::OnHit);` |
| Godot | `body_entered.connect(_on_hit)` |
| Bevy | no physics in the engine; an add-on such as Avian sends the events |
| Defold | `function on_message(self, id, m) if id == hash("contact_point_response") ..` |
| Ours, C | in FIXED_UPDATE: `engGetEntityContacts(w, e, &list, &n);` and loop |
| Ours, Lua | `function M:onCollisionEnter(other) .. end` |

## 5. Lose health and die
| Engine | Code |
|---|---|
| Unity | `other.GetComponent<Health>().hp -= 10;` `Destroy(gameObject);` |
| Unreal | `UGameplayStatics::ApplyDamage(..);` `Destroy();` |
| Godot | `body.hp -= 10` `queue_free()` |
| Bevy | `health.0 -= 10.0; commands.entity(e).despawn();` |
| Defold | `msg.post(other, "damage", {amount = 10})` `go.delete()` |
| Ours, C | `engGetComponent`, change, `engSetComponent`, `engDestroyEntity` |
| Ours, Lua | `other:destroy()` works; reading or writing Health: none |

## 6. Do something in 2 seconds
| Engine | Code |
|---|---|
| Unity | `await Awaitable.WaitForSecondsAsync(2);` |
| Unreal | `GetWorldTimerManager().SetTimer(H, this, &AEnemy::Explode, 2.f);` |
| Godot | `await get_tree().create_timer(2).timeout` |
| Bevy | `timer.tick(time.delta()); if timer.just_finished() { .. }` |
| Defold | `timer.delay(2, false, explode)` |
| Ours, C | none: count it yourself in a system |
| Ours, Lua | none: count it yourself in `onUpdate` |

## 7. Load another level
| Engine | Code |
|---|---|
| Unity | `await SceneManager.LoadSceneAsync("Level2");` |
| Unreal | `UGameplayStatics::OpenLevel(this, "Level2");` |
| Godot | `get_tree().change_scene_to_file("res://level2.tscn")` |
| Bevy | spawn a scene; what is unloaded is the game's to say |
| Defold | `msg.post("#level2", "load")` |
| Ours, C | none (`engLoadScene` is in the draft only) |
| Ours, Lua | `Scene.load(..)` |

## 8. Cast a ray
| Engine | Code |
|---|---|
| Unity | `Physics.Raycast(origin, dir, out var hit, 100)` |
| Unreal | `GetWorld()->LineTraceSingleByChannel(Hit, A, B, ECC_Visibility)` |
| Godot | `space.intersect_ray(PhysicsRayQueryParameters3D.create(a, b))` |
| Bevy | an add-on |
| Defold | `physics.raycast(a, b, groups)` |
| Ours, C | `engRaycast(w, rays, count, hits);` many at once |
| Ours, Lua | `Physics.raycast(origin, dir, 100)` |

## 9. Change all 10,000 of something
| Engine | Code |
|---|---|
| Unity | Entities and Burst: a second API |
| Unreal | Mass: a second API |
| Godot | a loop over nodes, or the servers: a second API |
| Bevy | an ordinary system |
| Defold | a loop over objects |
| Ours, C and C++ | an ordinary system over a query |
| Ours, Lua | none: scripts are one per entity |

## 10. Add your own data, shown in the editor
| Engine | Code |
|---|---|
| Unity | `public float hp = 100;` |
| Unreal | `UPROPERTY(EditAnywhere) float Hp = 100;` |
| Godot | `@export var hp := 100.0` |
| Bevy | `#[derive(Component, Reflect)] struct Health(f32);` no official editor |
| Defold | `go.property("hp", 100)` |
| Ours, C++ | `struct Health { float hp = 100; }; ENG_COMPONENT(Health, "game.Health", eng::field("hp", &Health::hp))` |
| Ours, C | a field table, a descriptor and a register call: about 8 lines |
| Ours, Lua | none |

## A wrong call
| Engine | A destroyed object | Another thread |
|---|---|---|
| Unity | C# exception | most calls: exception |
| Unreal | a bad raw pointer can crash; `TWeakObjectPtr` can be asked | often a crash or an assert |
| Godot | script error; a crash is possible from native code | scene tree: not safe; use `call_deferred` |
| Bevy | safe Rust: an error, or a panic, depending on the call | refused when compiling |
| Defold | Lua error or a logged error | scripts are single-threaded |
| Ours | `STALE_HANDLE` | `WRONG_THREAD` |
