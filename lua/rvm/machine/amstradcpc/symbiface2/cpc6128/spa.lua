-- Machine with a SYMBiFACE II: loads the addon (and the SmartWatch, 1MB RAM expansion and M4 Board addons, if
-- they are installed), then returns RVM's stock class.
require 'rvm.machine.amstradcpc.devices.misc.symbiface2'
pcall(require, 'rvm.machine.amstradcpc.devices.misc.smartwatch')
pcall(require, 'rvm.machine.amstradcpc.devices.mem.ram1mb')
pcall(require, 'rvm.machine.amstradcpc.devices.misc.m4')
return require 'rvm.machine.amstradcpc.cpc6128.spa'
