include $(sort $(wildcard $(BR2_EXTERNAL_TANTRAOS_PATH)/package/*/*.mk))

# 32-bit ARM: graphene's NEON and GCC-vector types are 16-byte aligned, but GTK
# keeps them in render nodes from malloc, which aligns to 8 bytes there. NEON
# stores with an alignment hint then fault (SIGBUS) on real hardware; QEMU does
# not check. The scalar type needs only 4-byte alignment. Changing it changes
# GTK's structures, so rebuild libgtk4 and everything above it after this.
ifeq ($(BR2_arm),y)
GRAPHENE_CONF_OPTS := $(filter-out -Darm_neon=true,$(GRAPHENE_CONF_OPTS)) -Darm_neon=false -Dgcc_vector=false
endif
